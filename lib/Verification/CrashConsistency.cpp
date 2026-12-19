#include "Analysis.h"
#include "Evaluations.h"
#include <algorithm>
#include <bit>
#include <deque>
#include <set>
#include <tuple>

namespace graphc::detail {
namespace {
using namespace finite;
constexpr std::string_view Format = "graphc.crash/1";
using Image = std::vector<int64_t>;
using Images = std::set<Image>;

Type actionType(const Type &cell) {
  return Type::variant({{"write", {{"index", Type::I64}, {"value", cell}}},
                        {"flush", {{"index", Type::I64}}},
                        {"sync", {}},
                        {"ack", {}},
                        {"nop", {}}},
                       0);
}

void checkPlan(const Type &plan, const Type &cell) {
  if ((plan.kind() != Type::Kind::Array && plan.kind() != Type::Kind::Vector) ||
      plan.part(0) != actionType(cell))
    throw Error("type", "expected an array or bounded vector of storage actions");
}

// Each chunk may have persisted any coherent prefix of the writes issued
// since its last completed flush. Keep *sets* of media images until a crash
// selects exactly one. This includes overwritten writes and torn stores.
struct Media {
  Image visible;
  Images durable;

  void store(size_t index, int64_t value, const std::vector<uint64_t> &masks, size_t limit,
             size_t &remaining) {
    visible[index] = value;
    for (auto mask : masks) {
      Images next;
      for (auto &old : durable) {
        if (!remaining)
          throw Error("budget", "media evaluation budget reached");
        --remaining;
        auto a = std::bit_cast<uint64_t>(old[index]);
        auto b = std::bit_cast<uint64_t>(value);
        next.insert(old);
        if ((a ^ b) & mask) {
          auto changed = old;
          changed[index] = std::bit_cast<int64_t>((a & ~mask) | (b & mask));
          next.insert(std::move(changed));
        }
        if (next.size() > limit)
          throw Error("budget", "max_images");
      }
      durable = std::move(next);
    }
  }

  void flush(size_t index) {
    Images next;
    for (auto image : durable) {
      image[index] = visible[index];
      next.insert(std::move(image));
    }
    durable = std::move(next);
  }
};

struct Job {
  Media media;
  Array allowed; // Empty at a live boundary, otherwise a recovery obligation.
  size_t parent;
  Object edge;
};
struct Violation {
  std::string reason;
  Object example;
};

struct Explorer {
  const Value &args;
  Evaluations evaluate;
  Machine writer, observer, specification;
  std::optional<Machine> recovery;
  Type disk, cell;
  Value initial;
  Alphabet requests;
  bool repeat;
  size_t maxStates, maxTransitions, maxImages;
  std::vector<uint64_t> masks;
  std::deque<Job> jobs;
  std::set<std::tuple<Image, Images, std::string>> seen;
  size_t from = 0, bytes = 0, transitions = 0, crashCuts = 0, live = 0, peak = 1;
  size_t remaining = 1024 * 1024;
  Object step;
  std::string phase;
  Object report;

  Explorer(Context &ctx, NodeID id, const Value &args)
      : args(args), evaluate(ctx), writer(ctx, id),
        observer(ctx, NodeID::parse(args.at("observe").string())),
        specification(ctx, NodeID::parse(args.at("specification").string())),
        repeat(args.find("repeat") && args.at("repeat").boolean()),
        maxStates(bound(args, "max_states", 1024, MaxStates)),
        maxTransitions(bound(args, "max_transitions", 16384, MaxTransitions)),
        maxImages(bound(args, "max_images", 1024, 4096)) {
    auto &sig = writer.signature();
    if (sig.parameters.size() != 2 || sig.parameters[1].kind() != Type::Kind::Array ||
        sig.parameters[1].part(0).kind() != Type::Kind::Integer)
      throw Error("type", "expected (Request, Disk) -> Plan with a fixed integer array Disk");
    disk = sig.parameters[1];
    cell = disk.part(0);
    checkPlan(sig.result, cell);
    auto &obs = observer.signature(), &spec = specification.signature();
    if (obs.parameters != std::vector<Type>{disk} ||
        spec.parameters != std::vector<Type>{sig.parameters[0], obs.result} ||
        spec.result != obs.result)
      throw Error("type", "expected observe(Disk) -> L and specification(Request, L) -> L");
    if (auto *ref = args.find("recover")) {
      recovery.emplace(ctx, NodeID::parse(ref->string()));
      if (recovery->signature().parameters != std::vector<Type>{disk})
        throw Error("type", "expected recover(Disk) -> Plan");
      checkPlan(recovery->signature().result, cell);
    }
    initial = normalize(disk, args.at("initial"));
    requests = alphabet(sig.parameters[0], args.find("requests"));
    if (encode(requests.events).size() > 128 * 1024)
      throw Error("limit", "request alphabet exceeds 128 KiB");
    auto atomic = bound(args, "atomic_bytes", cell.bits() / 8, cell.bits() / 8);
    if (!std::has_single_bit(atomic))
      throw Error("field",
                  "atomic_bytes must divide the cell into equal power-of-two chunks");
    auto bits = atomic * 8;
    for (size_t shift = 0; shift < cell.bits(); shift += bits) {
      // The top chunk includes the representation's sign extension.
      auto mask = ~uint64_t(0) << shift;
      if (shift + bits < cell.bits())
        mask &= ~(~uint64_t(0) << (shift + bits));
      masks.push_back(mask);
    }
    if (auto *offset = args.find("trace_offset"))
      offset->unsignedInteger();
    report = {{"format", Format},
              {"writer", writer.digest().hex()},
              {"observe", observer.digest().hex()},
              {"specification", specification.digest().hex()},
              {"recover", recovery ? Value(recovery->digest().hex()) : Value{}},
              {"repeat", repeat},
              {"atomic_bytes", atomic},
              {"all_requests", requests.exhaustive},
              {"request_count", requests.events.size()}};
    if (!requests.exhaustive)
      report["requests"] = requests.events;
  }

  [[noreturn]] void fail(std::string reason, Object info = {}) const {
    Array trace{step};
    for (auto at = from; at; at = jobs[at].parent)
      trace.emplace_back(jobs[at].edge);
    std::ranges::reverse(trace);
    auto example = tracePage(args, trace);
    example["initial"] = initial;
    example["phase"] = phase;
    example.merge(info);
    throw Violation{std::move(reason), std::move(example)};
  }

  void enqueue(const Media &media, const Array &allowed, Object edge) {
    if (!jobs.empty()) {
      if (transitions == maxTransitions)
        throw Error("budget", "max_transitions");
      ++transitions;
    }
    auto key = encode(allowed);
    if (!seen.emplace(media.visible, media.durable, key).second)
      return;
    if (jobs.size() >= maxStates)
      throw Error("budget", "max_states");
    bytes += (media.durable.size() + 1) * (sizeof(Image) + disk.length() * sizeof(int64_t)) +
             key.size() + encode(edge).size();
    if (bytes > MaxBytes)
      throw Error("budget", "bytes");
    jobs.push_back({media, allowed, from, std::move(edge)});
    live += allowed.empty();
  }

  void crash(const Media &media, const Array &allowed) {
    ++crashCuts;
    peak = std::max(peak, media.durable.size());
    for (auto &stable : media.durable) {
      auto edge = step;
      edge["surviving"] = disk.expand(stable);
      enqueue({stable, {stable}}, allowed, std::move(edge));
    }
  }

  Value observe(const Media &media) {
    phase = "observe";
    return evaluate(observer, {disk.expand(media.visible)});
  }

  void run(const Job &job, const Value &request, const Value &old) {
    bool recovering = !job.allowed.empty();
    Media media = job.media;
    auto start = disk.expand(media.visible);
    step = {{"phase", recovering ? "recover" : "write"}, {"start", start}, {"cut", 0}};
    Array allowed = job.allowed;
    Value expected, plan = Array{};
    if (recovering) {
      phase = "recover";
      if (recovery)
        plan = evaluate(*recovery, {start});
    } else {
      step["request"] = request;
      step["acknowledged"] = false;
      phase = "specification";
      expected = evaluate(specification, {request, old});
      allowed.push_back(old);
      if (old != expected)
        allowed.push_back(expected);
      phase = "write";
      plan = evaluate(writer, {request, start});
    }
    crash(media, allowed);
    bool acknowledged = false;
    size_t cut = 0;
    for (auto &action : plan.array()) {
      step["cut"] = ++cut;
      auto &[op, fields] = *action.object().begin();
      if (op == "ack") {
        if (acknowledged || recovering)
          fail("unexpected_ack");
        acknowledged = true;
        step["acknowledged"] = true;
        allowed = {expected};
      } else if (op == "sync") {
        media.durable = {media.visible};
      } else if (op == "write" || op == "flush") {
        auto index = fields.at("index").integer();
        if (index < 0 || size_t(index) >= media.visible.size())
          fail("cell_index", {{"index", index}});
        if (op == "flush")
          media.flush(index);
        else
          media.store(index, cell.flatten(fields.at("value")).front(), masks, maxImages,
                      remaining);
      } else if (op != "nop")
        throw Error("unsupported", "unknown storage operation");
      crash(media, allowed);
    }
    step["returned"] = true;
    if (!recovering) {
      step["acknowledged"] = true;
      allowed = {expected};
    }
    auto actual = observe(media);
    phase = recovering ? "recovery_result" : "write_result";
    if (std::ranges::find(allowed, actual) == allowed.end())
      fail(recovering ? "invalid_recovery" : "wrong_update",
           {{"expected", allowed},
            {"observed", actual},
            {"visible", disk.expand(media.visible)}});
    // Returning exposes a *particular* logical value. A later crash cannot
    // revisit the old/new decision, even if recovery left pending writes.
    crash(media, {actual});
    if (repeat)
      enqueue(media, {}, step);
  }

  void explore() {
    auto image = disk.flatten(initial);
    enqueue({image, {image}}, {}, {});
    try {
      for (from = 0; from < jobs.size(); ++from) {
        auto &job = jobs[from];
        if (!job.allowed.empty()) {
          run(job, {}, {});
          continue;
        }
        step = {{"phase", "idle"}, {"start", disk.expand(job.media.visible)}};
        auto old = observe(job.media);
        crash(job.media, {old});
        for (auto &request : requests.events)
          run(job, request, old);
      }
      report["status"] = "proven";
    } catch (const Error &e) {
      if (e.code == "budget" || e.code == "predicate_limit") {
        evaluate.ctx.nonReusable();
        report["status"] = "unknown";
        report["reason"] = e.code == "budget" ? e.what() : "evaluation budget reached";
      } else
        fail("guard", {{"guard", guard(e)}});
    }
  }

  Object check() {
    try {
      explore();
    } catch (const Violation &issue) {
      report["status"] = "disproven";
      report["reason"] = issue.reason;
      report["counterexample"] = issue.example;
    }
    report["complete"] = report.at("status").string() == "proven";
    report["states"] = jobs.size();
    report["live_states"] = live;
    report["recovery_states"] = jobs.size() - live;
    report["transitions"] = transitions;
    report["cuts"] = crashCuts;
    report["peak_images"] = peak;
    return report;
  }
};

std::string verify(Context &ctx, NodeID id, const Value &args) try {
  fields(args, {"initial", "observe", "specification", "recover", "requests", "atomic_bytes",
                "repeat", "max_states", "max_transitions", "max_images", "trace_offset"});
  return encode(Explorer(ctx, id, args).check());
} catch (const Error &e) {
  if (e.code != "unsupported")
    throw;
  return encode(Object{{"format", Format}, {"status", "unsupported"}, {"reason", e.what()}});
}
} // namespace
void registerCrashConsistency(Engine &engine) {
  engine.define("verify_crash_consistency", GRAPHC_CRASH_VERSION,
                Object{{"semantics", SemanticsVersion}, {"version", 1}}, verify);
}
} // namespace graphc::detail
