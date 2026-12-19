#include "../../lib/Runtime/HostProcess.h"
#include "Deployment.h"
#include <fcntl.h>
#include <unistd.h>

namespace graphc::deploy {
void syncDirectory(const Path &path) {
  detail::posix::Descriptor directory(
      open(path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
  if (directory.fd < 0)
    throw Error("deployment_io", "could not open deployment directory");
  int rc;
  do {
    rc = fsync(directory.fd);
  } while (rc < 0 && errno == EINTR);
  if (directory.finish() || rc != 0)
    throw Error("deployment_io", "could not persist deployment directory");
}
namespace {
std::string imageStream(const release::Bundle &bundle) { return "image." + bundle.id.hex(); }
std::string readyStream(const Proposal &proposal) { return "ready." + proposal.id.hex(); }
Path image(Local &local, const release::Bundle &bundle) {
  auto record = local.journal.head(imageStream(bundle));
  if (!record || digest(record->payload, "review") != bundle.review)
    throw Error("not_prepared", "missing verified replica image");
  auto token = NodeID::parse(record->payload.at("image").string());
  auto path = local.home / (token.str() + ".sqlite");
  require(std::filesystem::is_regular_file(std::filesystem::symlink_status(path)),
          "missing installed store");
  return path;
}

// Staging never edits an existing generation. Publishing this pointer only
// authorizes its use by the later readiness probe, never application traffic.
Object stage(Local &local, const Path &directory, const release::Bundle &bundle,
             const SessionOptions &options, bool audit) {
  auto stream = imageStream(bundle);
  Object response;
  if (local.journal.head(stream)) {
    if (audit) {
      // Keep audits independent of any previous imports at this replica.
      Store fresh(":memory:");
      auto checked = release::install(bundle, directory, fresh, options, true, false);
      response["audit_stats"] = checked.at("audit_stats");
    }
    response["image_reused"] = true;
    return response;
  }
  auto token = NodeID::random().str();
  auto path = local.home / (token + ".sqlite");
  struct Scratch {
    Path path;
    bool keep = false;
    ~Scratch() {
      if (keep)
        return;
      std::error_code ec;
      for (auto suffix : {"", "-wal", "-shm", "-journal"})
        std::filesystem::remove(path.string() + suffix, ec);
    }
  } scratch{path};
  {
    Store store(path.string());
    auto installed = release::install(bundle, directory, store, options, audit, false);
    response["imported_records"] = installed.at("records");
    response["validation_stats"] = installed.at("stats");
    if (audit)
      response["audit_stats"] = installed.at("audit_stats");
  }
  syncDirectory(local.home);
  local.journal.publish(stream, {},
                        Object{{"review", bundle.review.hex()}, {"image", token}});
  scratch.keep = true;
  response["image_reused"] = false;
  return response;
}

struct Installed {
  Store store;
  Engine engine;
  release::Plan plan;
  Installed(Local &local, const SessionOptions &options, const release::Bundle &bundle)
      : store(image(local, bundle).string()),
        engine(store, store.head(), CacheMode::LookupOnly),
        plan(release::checkInstalled(engine, options, bundle)) {}

  Object invoke(const SessionOptions &options, const Value &request, bool probe = false) {
    auto entry = NodeID::parse(plan.manifest.at("entry").string());
    auto signature = readSignature(engine.view(), entry);
    std::optional<Input> input;
    if (auto *v = request.find("input"))
      input = Input::parse(*v);
    if (signature.effects.input != bool(input) ||
        (probe && signature.effects.output != bool(request.find("output"))))
      throw Error("effects", "request does not match release input or output effects");
    std::string bytes;
    auto value = options.runner.execute(
        engine, entry, request.at("args").array(), nullptr, input ? &*input : nullptr,
        signature.effects.output ? &bytes : nullptr, &plan.objects);
    engine.event("jit_link");
    if (probe) {
      auto &expect = request.at("expected");
      bool matches = signature.result.indirect() ? value == expect
                                                 : signature.result.flatten(value) ==
                                                       signature.result.flatten(expect);
      if (!matches ||
          (signature.effects.output && Output::parse(request.at("output")).bytes() != bytes))
        throw Error("health", "replica probe produced a different observation", entry.str());
    }
    Object result{{"result", std::move(value)}};
    if (signature.effects.output)
      result["output"] = Output(std::move(bytes)).value();
    return result;
  }
};

void localReadiness(Local &local, const Proposal &proposal) {
  auto prepared = local.journal.head(readyStream(proposal));
  if (!prepared)
    throw Error("not_prepared", "replica must prepare this exact proposal");
  auto &claim = prepared->payload.at("claim");
  require(claim == proposal.readiness(local.member(), claim.at("audited").boolean()),
          "local readiness record differs from proposal");
}
} // namespace

Object prepare(Local &local, const Path &directory, const Path &key, Digest id,
               const SessionOptions &options, bool audit) {
  auto member = local.member();
  auto pin = local.fleet.key(member);
  auto proposal = Proposal::open(local.fleet, directory, id);
  proposal.parent(local.journal.head("active"));
  proposal.bundle.checkEnvironment(options);
  auto stream = readyStream(proposal);
  auto before = local.journal.head(stream);
  bool replay = before && (!audit || before->payload.at("claim").at("audited").boolean());
  Object work;
  if (!replay)
    work = stage(local, directory, proposal.bundle, options, audit);
  Installed installed(local, options, proposal.bundle);
  Value claim;
  if (replay) {
    localReadiness(local, proposal);
    claim = before->payload.at("claim");
  } else {
    installed.invoke(options, proposal.probe, true);
    proposal.parent(local.journal.head("active"));
    claim = proposal.readiness(member, audit);
    auto previous = before ? std::optional{before->digest} : std::nullopt;
    local.journal.publish(stream, previous, Object{{"claim", claim}});
  }
  auto receipt = exchange::attest(directory, Role::Ready, claim, key, pin);
  auto result = claim.object();
  result["receipt"] = receipt.hex();
  result["replayed"] = replay;
  result["stats"] = statistics(installed.engine);
  result.merge(work);
  return result;
}

Object activate(Local &local, const Path &directory, Digest id,
                const SessionOptions &options) {
  auto head = local.journal.head("active");
  bool replay = head && digest(head->payload, "decision") == id;
  auto decision = Decision::open(local.fleet, replay ? local.home : directory, id);
  auto &proposal = decision.proposal;
  if (!replay)
    proposal.parent(head);
  localReadiness(local, proposal);
  Installed installed(local, options, proposal.bundle);
  auto result = decision.describe();
  if (!replay) {
    decision.copyPrerequisites(directory, local.home);
    exchange::copyAttestation(directory, local.home, Role::Decision, id);
    syncDirectory(local.home);
    // Compare and swap the active generation last. In-flight requests can
    // finish using their previous immutable store.
    local.journal.publish("active", proposal.parent(head), result, id.hex());
  } else
    require(head->payload == result, "changed active replica");
  result["member"] = local.member();
  result["replayed"] = replay;
  result["stats"] = statistics(installed.engine);
  return result;
}

namespace {
Decision active(Local &local, std::optional<Digest> expected) {
  (void)local.member();
  auto head = local.journal.head("active");
  if (!head || (expected && digest(head->payload, "decision") != *expected))
    throw Error("conflict", "requested decision is not active");
  // No network or remote CAS dependency on the execution path. Re-open
  // the retained decision and its exact quorum under the local fleet pins.
  auto decision = Decision::open(local.fleet, local.home, digest(head->payload, "decision"));
  require(head->payload == decision.describe() && decision.proposal.epoch == head->serial,
          "inconsistent active replica");
  localReadiness(local, decision.proposal);
  return decision;
}
} // namespace

Object serving(Local &local, std::optional<Digest> id, const SessionOptions &options) {
  auto decision = active(local, id);
  Installed installed(local, options, decision.proposal.bundle);
  auto result = decision.describe();
  result["member"] = local.member();
  result["stats"] = statistics(installed.engine);
  return result;
}

Object run(Local &local, Digest id, const SessionOptions &options, const Value &args) {
  for (auto &[key, _] : args.object())
    require(key == "input" || key == "args", "unknown invocation field");
  auto decision = active(local, id);
  auto &proposal = decision.proposal;
  Installed installed(local, options, proposal.bundle);
  auto result = installed.invoke(options, args);
  result["member"] = local.member();
  result["decision"] = id.hex();
  result["release"] = proposal.bundle.id.hex();
  result["epoch"] = proposal.epoch;
  result["stats"] = statistics(installed.engine);
  return result;
}
} // namespace graphc::deploy
