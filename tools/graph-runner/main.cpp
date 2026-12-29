#include "../../lib/Runtime/HostProcess.h"
#include "Filter.h"
#include "Tasks.h"
#include "Transfers.h"
#include "graphc/Lowering/Compiler.h"
#include "graphc/Lowering/GuardCodes.h"
#include "graphc/Runtime/Protocol.h"
#include <algorithm>
#include <array>
#include <bit>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <llvm/ExecutionEngine/Orc/LLJIT.h>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/Support/TargetSelect.h>
#include <memory>
#include <sys/resource.h>
#include <sys/socket.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif

namespace {
using namespace graphc;
using namespace graphc::protocol;

void sendBytes(std::string_view remaining) noexcept {
  if (remaining.size() > MaxResponse + MaxOutputBytes + MaxCollectionBytes)
    std::_Exit(2);
  while (!remaining.empty()) {
    auto n = write(STDOUT_FILENO, remaining.data(), remaining.size());
    if (n < 0 && errno == EINTR)
      continue;
    if (n <= 0)
      std::_Exit(2);
    remaining.remove_prefix(static_cast<size_t>(n));
  }
}
[[noreturn]] void sendReply(std::string_view remaining) noexcept {
  sendBytes(remaining);
  std::_Exit(0);
}

// After restricting the worker, both normal and guard exits use this fixed
// buffer and bypass JIT and allocator teardown.
constexpr std::string_view implementation = GRAPHC_WORKER_VERSION;
constexpr size_t tag = ReplyMagic.size() + implementation.size();
static_assert(tag + 3 + MaxCases * (MaxSlots + 4) * 8 <= MaxResponse);
static_assert(MaxCases <= 256 && tag + 20 <= MaxResponse && MaxExpressionOperations < 65536);
char response[MaxResponse + MaxOutputBytes + MaxCollectionBytes];
static_assert(GridMagic.size() == ReplyMagic.size() && MaxGrid <= 65536 &&
              tag + 4 + MaxGrid * 8 <= MaxResponse);
bool gridMode = false;
size_t currentCase = 0;
size_t calls = 0;

void word(char *out, uint64_t bits) noexcept {
  for (size_t i = 0; i < 8; ++i)
    out[i] = static_cast<char>(bits >> (56 - 8 * i));
}

void readExact(char *cursor, size_t remaining) noexcept {
  while (remaining) {
    auto n = read(STDIN_FILENO, cursor, remaining);
    if (n < 0 && errno == EINTR)
      continue;
    if (n <= 0 || static_cast<size_t>(n) > remaining)
      std::_Exit(2);
    cursor += n;
    remaining -= static_cast<size_t>(n);
  }
}

// Input is pulled only after the previous graph activation and all of
// its transient loans are gone. The supervisor stages output privately.
size_t page(StreamPhase phase, size_t index, GCMemory &m, std::string &data) noexcept {
  if (*m.written > m.capacity || index > MaxStreamPages)
    std::_Exit(2);
  static_assert(StreamMagic.size() == ReplyMagic.size());
  char request[tag + StreamHeader];
  std::copy(StreamMagic.begin(), StreamMagic.end(), request);
  std::copy(implementation.begin(), implementation.end(), request + StreamMagic.size());
  request[tag] = static_cast<char>(phase);
  word(request + tag + 1, index);
  word(request + tag + 9, *m.written);
  sendBytes({request, sizeof request});
  sendBytes({reinterpret_cast<const char *>(m.sink), *m.written});
  *m.written = 0;
  char header[PageMagic.size() + 8];
  readExact(header, sizeof header);
  if (!std::string_view(header, sizeof header).starts_with(PageMagic))
    std::_Exit(2);
  size_t size = 0;
  for (size_t j = PageMagic.size(); j < sizeof header; ++j)
    size = (size << 8) | static_cast<unsigned char>(header[j]);
  if (size > data.size() || (phase != Pull && size))
    std::_Exit(2);
  readExact(data.data(), size);
  m.length = size;
  return size;
}

extern "C" [[noreturn]] void graphc_fail(int64_t code, uint64_t hi, uint64_t lo,
                                         uint64_t site) noexcept;

// No allocation, resolution or provider code after filtering. There is one
// outstanding call per worker. Only value bytes ever leave the invocation.
uint8_t transfer[MaxExternalBytes];
void exchange(uint64_t hi, uint64_t lo, uint64_t site, uint64_t in, uint64_t out,
              int64_t *frame, GCMemory *memory, uint64_t layout, uint64_t kind) noexcept {
  // Send the first over-budget request for a located diagnostic. The
  // supervisor rejects it before dispatching to any provider.
  if (!site || site > MaxExpressionOperations || in > MaxSlots || !out || out > MaxSlots ||
      ++calls > MaxCalls + 1)
    std::_Exit(2);
  static_assert(CallMagic.size() == ReplyMagic.size() && MaxSlots <= 255);
  char request[tag + CallHeader + MaxSlots * 8];
  std::copy(CallMagic.begin(), CallMagic.end(), request);
  std::copy(implementation.begin(), implementation.end(), request + CallMagic.size());
  auto *header = request + tag;
  header[CallCase] = static_cast<char>(currentCase);
  word(header + CallNode, hi);
  word(header + CallNode + 8, lo);
  header[CallSite] = static_cast<char>(site >> 8);
  header[CallSite + 1] = static_cast<char>(site);
  for (size_t i = 0; i < 4; ++i)
    word(header + CallKey + i * 8, frame[i]);
  header[CallInputs] = static_cast<char>(in);
  header[CallOutputs] = static_cast<char>(out);
  uint64_t used = 0, end = 0;
  for (; layout; layout >>= 8) {
    auto parameter = layout & 255;
    if (!parameter)
      continue;
    auto slot = parameter & 63;
    if (slot < end || slot + 3 > in)
      std::_Exit(2);
    auto *descriptor = frame + 4 + slot;
    uint64_t bytes = 0;
    if (auto code = graphc_copy_view(memory, parameter >> 6, descriptor, transfer + used,
                                     sizeof transfer - used, &bytes))
      graphc_fail(code, hi, lo, site);
    descriptor[0] = static_cast<int64_t>(bytes);
    descriptor[1] = descriptor[2] = 0;
    end = slot + 3;
    used += bytes;
  }
  for (size_t j = 0; j < 4; ++j)
    header[CallPayload + j] = static_cast<char>(used >> (24 - 8 * j));
  for (size_t i = 0; i < in; ++i)
    word(header + CallHeader + i * 8, frame[4 + i]);
  sendBytes({request, tag + CallHeader + in * 8});
  if (used)
    sendBytes({reinterpret_cast<const char *>(transfer), used});

  constexpr auto prefix = ResultMagic.size() + 1;
  char reply[prefix + MaxSlots * 8];
  readExact(reply, prefix + out * 8);
  if (std::string_view(reply, ResultMagic.size()) != ResultMagic ||
      static_cast<unsigned char>(reply[prefix - 1]) != out)
    std::_Exit(2);
  for (size_t i = 0; i < out; ++i) {
    uint64_t bits = 0;
    for (size_t j = 0; j < 8; ++j)
      bits = (bits << 8) | static_cast<unsigned char>(reply[prefix + i * 8 + j]);
    frame[i] = std::bit_cast<int64_t>(bits);
  }
  if (kind) {
    if (out != 1 || uint64_t(frame[0]) > sizeof transfer)
      std::_Exit(2);
    readExact(reinterpret_cast<char *>(transfer), frame[0]);
    if (auto code = graphc_own_buffer(memory, kind, transfer, frame[0], frame))
      graphc_fail(code, hi, lo, site);
  }
}

extern "C" void graphc_external(uint64_t hi, uint64_t lo, uint64_t site, uint64_t in,
                                uint64_t out, int64_t *frame) noexcept {
  exchange(hi, lo, site, in, out, frame, nullptr, 0, 0);
}

extern "C" void graphc_buffered(uint64_t hi, uint64_t lo, uint64_t site, uint64_t in,
                                uint64_t out, int64_t *frame, GCMemory *memory,
                                uint64_t layout, uint64_t kind) noexcept {
  if (!memory || (!layout && !kind))
    std::_Exit(2);
  exchange(hi, lo, site, in, out, frame, memory, layout, kind);
}

extern "C" [[noreturn]] void graphc_fail(int64_t code, uint64_t hi, uint64_t lo,
                                         uint64_t site) noexcept {
  if (guardReason(code).empty() || site > MaxExpressionOperations)
    std::_Exit(2);
  if (gc_task_child())
    gc_task_guard(code, hi, lo, site);
  response[tag] = static_cast<char>(code);
  size_t index = tag + 1;
  if (gridMode)
    response[index++] = static_cast<char>(currentCase >> 8);
  response[index] = static_cast<char>(currentCase);
  word(response + index + 1, hi);
  word(response + index + 9, lo);
  response[index + 17] = static_cast<char>(site >> 8);
  response[index + 18] = static_cast<char>(site);
  sendReply({response, index + 19});
}

[[noreturn]] void fail(const Error &error) {
  sendReply(encode(Object{{"worker", implementation},
                          {"error", error.code},
                          {"message", error.what()},
                          {"node", error.node}}));
}

void limit(int resource, rlim_t amount) {
  rlimit current{};
  if (getrlimit(resource, &current) < 0)
    throw Error("isolation", "cannot read process resource limit");
  auto bound = std::min(amount, current.rlim_cur);
  rlimit limits{bound, bound};
  if (setrlimit(resource, &limits) < 0)
    throw Error("isolation", "cannot set process resource limit " + std::to_string(resource));
}
void restrictWorker() {
  // Keep the ordinary three-second soft limit until the validated
  // request selects a (still bounded) multi-activation stream.
  rlimit cpu{};
  if (getrlimit(RLIMIT_CPU, &cpu) < 0)
    throw Error("isolation", "cannot read worker CPU limit");
  cpu.rlim_max = std::min<rlim_t>(cpu.rlim_cur, 30);
  cpu.rlim_cur = std::min<rlim_t>(cpu.rlim_max, 3);
  if (setrlimit(RLIMIT_CPU, &cpu) < 0)
    throw Error("isolation", "cannot restrict worker CPU");
  limit(RLIMIT_CORE, 0);
  limit(RLIMIT_FSIZE, 0);
  limit(RLIMIT_NOFILE, 64);
  limit(RLIMIT_STACK, 8 * 1024 * 1024);
#if defined(__linux__) && !defined(GRAPHC_SANITIZED)
  limit(RLIMIT_AS, 1024 * 1024 * 1024);
#endif
#ifdef __linux__
  if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) < 0)
    throw Error("isolation", "cannot set no-new-privileges");
#endif
  if (chdir("/") < 0)
    throw Error("isolation", "cannot leave working directory");
}
std::string receive(size_t size) {
  std::string bytes(size, '\0');
  size_t offset = 0;
  while (offset < size) {
    auto n = read(STDIN_FILENO, bytes.data() + offset, size - offset);
    if (n < 0 && errno == EINTR)
      continue;
    if (n <= 0)
      throw Error("protocol", "truncated worker input");
    offset += static_cast<size_t>(n);
  }
  return bytes;
}
void check(llvm::Error error) {
  if (error)
    throw Error("jit", llvm::toString(std::move(error)).substr(0, 1024));
}
template <class T> T unwrap(llvm::Expected<T> expected) {
  if (!expected)
    check(expected.takeError());
  return std::move(*expected);
}

// Synchronize with the supervisor. Reading the clock and computing durations
// stay outside the filtered process, including on Linux without a vDSO.
void profileBarrier(size_t phase) noexcept {
  char message[tag + 1];
  static_assert(ProfileMagic.size() == ReplyMagic.size());
  std::copy(ProfileMagic.begin(), ProfileMagic.end(), message);
  std::copy(implementation.begin(), implementation.end(), message + ProfileMagic.size());
  message[tag] = static_cast<char>(phase);
  sendBytes({message, sizeof message});
  char ack[ProfileMagic.size()];
  readExact(ack, sizeof ack);
  if (std::string_view(ack, sizeof ack) != ProfileMagic)
    std::_Exit(2);
}

Value receiveHeader() {
  size_t length = 0;
  for (unsigned char byte : receive(4))
    length = (length << 8) | byte;
  if (length > MaxHeader)
    throw Error("protocol", "oversized header");
  return decode(receive(length));
}

uint64_t elapsed(std::chrono::steady_clock::time_point start) {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now() - start)
      .count();
}

void reportLink(uint64_t duration, bool isTemplate) {
  std::string receipt(TestLinkMagic);
  if (isTemplate)
    receipt += implementation;
  auto offset = receipt.size();
  receipt.resize(offset + 8);
  word(receipt.data() + offset, duration);
  sendBytes(receipt);
}

struct LinkPlan {
  NodeID entry;
  bool framed, reads, writes, memory;
  bool operator==(const LinkPlan &) const = default;
};

struct TestCode {
  LinkPlan plan;
  llvm::orc::ExecutorAddr address;
};

// The template stays single-threaded, and inactive platforms do not run
// object initializers. All object symbols resolve before any fork.
std::unique_ptr<llvm::orc::LLJIT> linkObjects(const Array &sizes, bool memory,
                                              bool external) {
  if (llvm::InitializeNativeTarget() || llvm::InitializeNativeTargetAsmPrinter())
    throw Error("jit", "native target initialization failed");
  auto jit = unwrap(llvm::orc::LLJITBuilder()
                        .setNumCompileThreads(0)
                        .setLinkProcessSymbolsByDefault(false)
                        .setPlatformSetUp(llvm::orc::setUpInactivePlatform)
                        .create());
  llvm::orc::SymbolMap runtime;
  runtime[jit->mangleAndIntern("graphc_fail")] = llvm::orc::ExecutorSymbolDef(
      llvm::orc::ExecutorAddr::fromPtr(&graphc_fail),
      llvm::JITSymbolFlags::Exported | llvm::JITSymbolFlags::Callable);
  if (memory)
    runtime[jit->mangleAndIntern("graphc_memory")] = llvm::orc::ExecutorSymbolDef(
        llvm::orc::ExecutorAddr::fromPtr(&graphc_memory),
        llvm::JITSymbolFlags::Exported | llvm::JITSymbolFlags::Callable);
  if (memory)
    runtime[jit->mangleAndIntern("graphc_own_buffer")] = llvm::orc::ExecutorSymbolDef(
        llvm::orc::ExecutorAddr::fromPtr(&graphc_own_buffer),
        llvm::JITSymbolFlags::Exported | llvm::JITSymbolFlags::Callable);
  if (external)
    runtime[jit->mangleAndIntern("graphc_external")] = llvm::orc::ExecutorSymbolDef(
        llvm::orc::ExecutorAddr::fromPtr(&graphc_external),
        llvm::JITSymbolFlags::Exported | llvm::JITSymbolFlags::Callable);
  if (external && memory)
    runtime[jit->mangleAndIntern("graphc_buffered")] = llvm::orc::ExecutorSymbolDef(
        llvm::orc::ExecutorAddr::fromPtr(&graphc_buffered),
        llvm::JITSymbolFlags::Exported | llvm::JITSymbolFlags::Callable);
  check(jit->getMainJITDylib().define(llvm::orc::absoluteSymbols(std::move(runtime))));
  size_t remaining = MaxInput;
  for (const auto &size : sizes) {
    if (size.integer() <= 0 || static_cast<uint64_t>(size.integer()) > remaining)
      throw Error("protocol", "oversized object");
    remaining -= size.integer();
    auto bytes = receive(size.integer());
    check(jit->addObjectFile(llvm::MemoryBuffer::getMemBufferCopy(bytes, "graphc-unit")));
  }
  return jit;
}

[[noreturn]] void execute(bool profile, bool test = false, const TestCode *code = nullptr) {
  auto request = receiveHeader();
  if (request.at("version").integer() != Version ||
      request.at("worker").string() != GRAPHC_WORKER_VERSION)
    throw Error("protocol", "execution worker implementation mismatch");
  const auto &cases = request.at("cases").array();
  const auto &sizes = request.at("sizes").array();
  NodeID entry = NodeID::parse(request.at("entry").string());
  if (cases.empty() || cases.size() > (gridMode ? MaxGrid : MaxCases) ||
      sizes.empty() != bool(code) || sizes.size() > MaxUnits)
    throw Error("protocol", "invalid worker header");
  const bool framed = request.at("framed").boolean();
  const size_t stream = request.at("stream").unsignedInteger();
  const bool reads = stream || !request.at("data").isNull();
  const bool writes = request.at("writes").boolean();
  const bool external = request.at("external").boolean();
  std::string data;
  if (stream) {
    if (stream > MaxInputBytes || !request.at("data").isNull() || !writes || external ||
        !framed || cases.size() != 1)
      throw Error("protocol", "invalid stream mode");
    data.resize(stream);
  } else if (reads) {
    auto size = static_cast<uint64_t>(request.at("data").integer());
    if (!framed || size > MaxInputBytes)
      throw Error("protocol", "invalid input snapshot length");
    data = receive(size);
  }
  auto in = static_cast<uint64_t>(request.at("inputs").integer());
  auto out = static_cast<uint64_t>(request.at("outputs").integer());
  auto &schedule = request.at("tasks");
  bool parallel = !schedule.isNull();
  auto repetitions = profile ? request.at("profile").unsignedInteger() : 0;
  if (profile && (!repetitions || repetitions > ProfileMaxCalls / cases.size() || parallel ||
                  reads || writes || external || !request.at("memory").isNull()))
    throw Error("protocol", "expected a bounded pure profile request");
  if (gridMode &&
      (request.at("grid") != 1 || profile || parallel || reads || writes || external ||
       !request.at("memory").isNull() || !in || in > MaxParameters || out != 1))
    throw Error("protocol", "expected a pure scalar grid");
  if (request.object().size() != (profile || gridMode ? 15 : 14) ||
      (parallel && (reads || writes || external || !request.at("memory").isNull())) ||
      ((writes || external || !request.at("memory").isNull()) && !framed) ||
      in > (framed ? MaxSlots : MaxParameters) || !out || out > (framed ? MaxSlots : 1))
    throw Error("protocol", "invalid worker frame");
  for (const auto &row : cases) {
    if (row.array().size() != in)
      throw Error("protocol", "incorrect input width");
    for (const auto &item : row.array())
      (void)item.integer();
  }

  worker::Transfers transfers(request.at("memory"), cases, in, out);
  if (stream && (!transfers.streamState() || in != 3 || out != 1))
    throw Error("protocol", "invalid stream state");
  rlimit cpu{};
  if (getrlimit(RLIMIT_CPU, &cpu) < 0)
    throw Error("isolation", "cannot read execution CPU limit");
  if (stream)
    cpu.rlim_cur = cpu.rlim_max;
  else
    cpu.rlim_max = cpu.rlim_cur;
  if (setrlimit(RLIMIT_CPU, &cpu) < 0)
    throw Error("isolation", "cannot restrict execution CPU");
  auto arguments = receive(transfers.bytes);
  std::unique_ptr<uint8_t[]> region;
  if (transfers.budget) {
    region.reset(new (std::nothrow) uint8_t[transfers.budget]);
    if (!region)
      throw Error("allocation", "cannot reserve worker memory", entry.str());
  }
  LinkPlan plan{entry, framed, reads, writes, transfers.active};
  if (code && (code->plan != plan || parallel || external || stream || gridMode || profile))
    throw Error("protocol", "test activation does not match the linked template");
  auto linkStart = std::chrono::steady_clock::now();
  auto jit = code ? nullptr : linkObjects(sizes, transfers.active, external);
  llvm::orc::ExecutorAddr address;
  GCTaskPlan tasks{};
  if (parallel) {
    tasks = worker::taskPlan(schedule, entry, in, out, cases.size(),
                             [&](const std::string &name) {
                               return unwrap(jit->lookup(name)).toPtr<GCTaskCall>();
                             });
    if (!gc_task_install())
      throw Error("isolation", "cannot install task cancellation handlers");
  } else
    address = code ? code->address
                   : unwrap(jit->lookup(
                         hostSymbol(entry, framed, {reads, writes, transfers.active})));
  if (test)
    reportLink(elapsed(linkStart), false);
  using Entry =
      int64_t (*)(int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t);
  using Framed = void (*)(const int64_t *, int64_t *);
  using WithInput = void (*)(const int64_t *, int64_t *, const uint8_t *, uint64_t);
  using WithOutput = void (*)(const int64_t *, int64_t *, uint8_t *, uint64_t, uint64_t *);
  using WithIO = void (*)(const int64_t *, int64_t *, const uint8_t *, uint64_t, uint8_t *,
                          uint64_t, uint64_t *);
  using WithMemory = void (*)(const int64_t *, int64_t *, const uint8_t *, uint64_t,
                              uint8_t *, uint64_t, uint64_t *, GCMemory *);
  // No result or captured output is sent before the entire batch succeeds.
  // Give every case the full semantic capacity even near the batch limit.
  // Let the allocator use demand-zero pages for this fixed-size buffer.
  // Value-initializing an array eagerly touches every page for tiny fixtures.
  std::unique_ptr<uint8_t, decltype(&std::free)> buffer(nullptr, &std::free);
  if (writes) {
    buffer.reset(static_cast<uint8_t *>(std::calloc(MaxOutputBytes, 1)));
    if (!buffer)
      throw Error("allocation", "cannot reserve worker output", entry.str());
  }
  size_t available = MaxOutputBytes;
  size_t collectionBytes = MaxCollectionBytes;
  auto require = [&](int code) noexcept {
    if (!code)
      return;
    uint64_t high = 0, low = 0;
    for (size_t i = 0; i < 8; ++i) {
      high = (high << 8) | entry.bytes[i];
      low = (low << 8) | entry.bytes[i + 8];
    }
    graphc_fail(code, high, low, 0);
  };
  auto magic = gridMode ? GridMagic : ReplyMagic;
  std::copy(magic.begin(), magic.end(), response);
  std::copy(implementation.begin(), implementation.end(), response + ReplyMagic.size());
  response[tag] = 0;
  auto *cursor = response + tag + 1;
  if (gridMode)
    *cursor++ = static_cast<char>((cases.size() - 1) >> 8);
  *cursor++ = static_cast<char>(cases.size() - 1);
  *cursor++ = static_cast<char>(out);
  std::vector<std::array<int64_t, MaxSlots>> inputs(cases.size());
  for (size_t i = 0; i < cases.size(); ++i)
    for (size_t j = 0; j < in; ++j)
      inputs[i][j] = cases[i].array()[j].integer();

  // For a task group this process only coordinates. Each single-use
  // child installs the ordinary pure-worker filter before entering JIT code.
  if (!parallel && !worker::restrictExecution(external || stream || profile))
    fail(Error("isolation", "cannot install worker syscall filter"));
  if (test || code)
    sendBytes(TestRunMagic);
  auto pure = [&](const auto &input, auto &output) noexcept {
    if (framed)
      address.toPtr<Framed>()(input.data(), output.data());
    else {
      std::array<int64_t, MaxParameters> scalars{};
      std::copy_n(input.begin(), MaxParameters, scalars.begin());
      output[0] = std::apply(address.toPtr<Entry>(), scalars);
    }
  };
  if (profile) {
    std::array<int64_t, MaxSlots> scratch{};
    // First touch and guards before timing. The ordinary pass below
    // returns the complete observation even for wide aggregate results.
    for (currentCase = 0; currentCase < inputs.size(); ++currentCase)
      pure(inputs[currentCase], scratch);
    profileBarrier(0);
    for (size_t sample = 1; sample <= ProfileSamples; ++sample) {
      for (size_t n = 0; n < repetitions; ++n)
        for (currentCase = 0; currentCase < inputs.size(); ++currentCase)
          pure(inputs[currentCase], scratch);
      profileBarrier(sample);
    }
  }
  for (currentCase = 0; currentCase < inputs.size(); ++currentCase) {
    // Full frames keep a mismatched request width within the allocation.
    auto &input = inputs[currentCase];
    std::array<int64_t, MaxSlots> output{};
    uint64_t written = 0;
    GCMemory m{};
    GCTaskCounters counters{};
    if (parallel) {
      GCTaskOutcome value{};
      switch (gc_task_run(&tasks, input.data(), worker::restrictTask, &value, &counters)) {
      case GC_TASK_OK:
        std::copy_n(value.result, out, output.begin());
        break;
      case GC_TASK_GUARD:
        graphc_fail(value.code, value.high, value.low, value.site);
      case GC_TASK_TIMEOUT:
        throw Error("timeout", "task group exceeded its deadline", entry.str());
      case GC_TASK_CANCELLED:
        throw Error("cancelled", "task group was cancelled", entry.str());
      case GC_TASK_ISOLATION:
        throw Error("isolation", "cannot restrict task child", entry.str());
      default:
        throw Error("worker", "task failed before a complete join", entry.str());
      }
    } else if (transfers.active) {
      require(graphc_init(&m, region.get(), transfers.budget,
                          reinterpret_cast<const uint8_t *>(data.data()), data.size(),
                          buffer.get(), writes ? MaxOutputBytes : 0, &written));
      require(transfers.import(
          m, currentCase, reinterpret_cast<const uint8_t *>(arguments.data()), input.data()));
      auto invoke = [&]() noexcept {
        address.toPtr<WithMemory>()(input.data(), output.data(), m.input, m.length, m.sink,
                                    m.capacity, m.written, &m);
      };
      m.input_stable = !stream;
      if (stream) {
        size_t bytes = 0;
        for (size_t n = 0; page(Pull, n, m, data); ++n) {
          if (n >= MaxStreamPages || m.length > MaxStreamBytes - bytes)
            std::_Exit(2);
          bytes += m.length;
          input[1] = static_cast<int64_t>(n);
          input[2] = 0;
          invoke();
          if (output[0] != 1)
            require(guardCode("assertion"));
        }
        for (size_t n = 0;; ++n) {
          if (n >= MaxStreamPages)
            require(GC_OUTPUT_LIMIT);
          input[1] = static_cast<int64_t>(n);
          input[2] = 1;
          invoke();
          if (output[0] != 0 && output[0] != 1)
            std::_Exit(2);
          page(output[0] ? Drain : Complete, n, m, data);
          if (!output[0])
            break;
        }
      } else {
        invoke();
      }
    } else if (reads && writes)
      address.toPtr<WithIO>()(input.data(), output.data(),
                              reinterpret_cast<const uint8_t *>(data.data()), data.size(),
                              buffer.get(), MaxOutputBytes, &written);
    else if (writes)
      address.toPtr<WithOutput>()(input.data(), output.data(), buffer.get(), MaxOutputBytes,
                                  &written);
    else if (reads)
      address.toPtr<WithInput>()(input.data(), output.data(),
                                 reinterpret_cast<const uint8_t *>(data.data()), data.size());
    else
      pure(input, output);
    for (size_t j = 0; j < out; ++j) {
      // The private return ticket is never sent back.
      word(cursor, transfers.result ? 0 : static_cast<uint64_t>(output[j]));
      cursor += 8;
    }
    if (parallel) {
      *cursor++ = static_cast<char>(counters.started);
      *cursor++ = static_cast<char>(counters.peak);
      *cursor++ = static_cast<char>(counters.cancelled);
    }
    if (transfers.active) {
      word(cursor, m.peak);
      word(cursor + 8, m.allocations);
      cursor += 16;
      if (transfers.result) {
        uint64_t size = 0;
        int code =
            graphc_export(&m, transfers.result, output[0],
                          reinterpret_cast<uint8_t *>(cursor + 8), collectionBytes, &size);
        if (code == GC_OUTPUT_LIMIT) {
          response[tag] = static_cast<char>(BatchCollectionLimit);
          sendReply({response, tag + 1});
        }
        require(code);
        require(graphc_release(&m, output[0]));
        collectionBytes -= size;
        word(cursor, size);
        cursor += 8 + size;
      }
      require(transfers.finish(m, input.data()));
    }
    if (writes) {
      if (written > MaxOutputBytes)
        std::_Exit(2);
      if (written > available) {
        response[tag] = static_cast<char>(BatchOutputLimit);
        sendReply({response, tag + 1});
      }
      available -= written;
      word(cursor, written);
      cursor += 8;
      cursor = std::copy_n(buffer.get(), written, cursor);
    }
  }
  sendReply({response, static_cast<size_t>(cursor - response)});
}
volatile sig_atomic_t stopped = 0;

void stopTemplate(int) noexcept {
  stopped = 1;
  (void)shutdown(STDIN_FILENO, SHUT_RDWR);
}

int receiveActivation() {
  char request = 0;
  iovec payload{&request, 1};
  alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int))]{};
  msghdr message{};
  message.msg_iov = &payload;
  message.msg_iovlen = 1;
  message.msg_control = control;
  message.msg_controllen = sizeof(control);
  ssize_t received;
  do {
    received = recvmsg(STDIN_FILENO, &message, 0);
  } while (received < 0 && errno == EINTR && !stopped);
  if (!received || stopped)
    return -1;
  auto *descriptor = CMSG_FIRSTHDR(&message);
  if (received != 1 || request != TemplateActivation || (message.msg_flags & MSG_CTRUNC) ||
      !descriptor || descriptor->cmsg_len != CMSG_LEN(sizeof(int)) ||
      descriptor->cmsg_level != SOL_SOCKET || descriptor->cmsg_type != SCM_RIGHTS)
    throw Error("protocol", "invalid test activation socket");
  int fd = -1;
  std::memcpy(&fd, CMSG_DATA(descriptor), sizeof(fd));
  if (fd <= STDERR_FILENO)
    throw Error("protocol", "invalid test activation descriptor");
  return fd;
}

void reportNumber(uint64_t value) {
  char bytes[8];
  word(bytes, value);
  size_t offset = 0;
  while (offset < sizeof(bytes)) {
    auto count = write(STDOUT_FILENO, bytes + offset, sizeof(bytes) - offset);
    if (count < 0 && errno == EINTR)
      continue;
    if (count <= 0)
      throw Error("protocol", "could not report isolated test status");
    offset += static_cast<size_t>(count);
  }
}

void configureSignal(int number, void (*handler)(int)) {
  struct sigaction action{};
  action.sa_handler = handler;
  if (sigemptyset(&action.sa_mask) < 0 || sigaction(number, &action, nullptr) < 0)
    throw Error("isolation", "cannot configure test template signal handler");
}

void wakeTemplate(int) noexcept {}

std::optional<int> collectActivation(graphc::detail::posix::Child &child) {
  // Block both signals before checking the child and stop flag. sigsuspend
  // releases them atomically with the wait, including exit between syscalls.
  struct SignalMask {
    sigset_t previous{};
    bool active = false;
    ~SignalMask() {
      if (active)
        (void)sigprocmask(SIG_SETMASK, &previous, nullptr);
    }
  } mask;
  sigset_t notifications{};
  if (sigemptyset(&notifications) < 0 || sigaddset(&notifications, SIGCHLD) < 0 ||
      sigaddset(&notifications, SIGTERM) < 0 ||
      sigprocmask(SIG_BLOCK, &notifications, &mask.previous) < 0)
    throw Error("isolation", "cannot block test template notifications");
  mask.active = true;
  auto waiting = mask.previous;
  if (sigdelset(&waiting, SIGCHLD) < 0 || sigdelset(&waiting, SIGTERM) < 0)
    throw Error("isolation", "cannot configure test template notifications");
  int status;
  while (!stopped) {
    int rc = child.collect(status, WNOHANG);
    if (rc == EINTR)
      continue;
    if (rc)
      throw Error("worker", "cannot reap isolated test activation");
    if (child.pid <= 0)
      return status;
    if (sigsuspend(&waiting) < 0 && errno != EINTR)
      throw Error("worker", "cannot wait for isolated test exit");
  }
  return std::nullopt;
}

[[noreturn]] void activate(int fd, const TestCode &code) {
  if (dup2(fd, STDIN_FILENO) < 0 || dup2(fd, STDOUT_FILENO) < 0 || close(fd) < 0)
    std::_Exit(2);
  configureSignal(SIGTERM, SIG_DFL);
  configureSignal(SIGPIPE, SIG_DFL);
  configureSignal(SIGCHLD, SIG_DFL);
  execute(false, false, &code);
}

[[noreturn]] void testTemplate() {
  auto request = receiveHeader();
  if (request.object().size() != 8 || request.at("version").integer() != Version ||
      request.at("worker").string() != implementation)
    throw Error("protocol", "invalid test template header");
  auto &sizes = request.at("sizes").array();
  if (sizes.empty() || sizes.size() > MaxUnits)
    throw Error("protocol", "invalid test template object count");
  LinkPlan plan{NodeID::parse(request.at("entry").string()), request.at("framed").boolean(),
                request.at("reads").boolean(), request.at("writes").boolean(),
                request.at("memory").boolean()};
  if (!plan.framed && (plan.reads || plan.writes || plan.memory))
    throw Error("protocol", "invalid test template frame");
  auto started = std::chrono::steady_clock::now();
  auto jit = linkObjects(sizes, plan.memory, false);
  TestCode code{plan, unwrap(jit->lookup(hostSymbol(
                          plan.entry, plan.framed, {plan.reads, plan.writes, plan.memory})))};
  configureSignal(SIGTERM, stopTemplate);
  configureSignal(SIGPIPE, SIG_IGN);
  configureSignal(SIGCHLD, wakeTemplate);
  reportLink(elapsed(started), true);

  namespace posix = graphc::detail::posix;
  while (!stopped) {
    posix::Descriptor socket(receiveActivation());
    if (socket.fd < 0)
      break;
    auto pid = fork();
    if (pid < 0)
      throw Error("worker", "cannot fork an isolated test activation");
    if (!pid)
      activate(socket.fd, code);
    posix::Child child(pid);
    if (stopped)
      break;
    if (socket.finish())
      throw Error("worker", "cannot close activation socket in its template");
    reportNumber(pid);
    char complete = 0;
    ssize_t readCount;
    do {
      readCount = read(STDIN_FILENO, &complete, 1);
    } while (readCount < 0 && errno == EINTR && !stopped);
    if (stopped || readCount != 1 || complete != TemplateComplete)
      break;
    auto status = collectActivation(child);
    if (!status || stopped)
      break;
    reportNumber(static_cast<unsigned>(*status));
  }
  std::_Exit(0);
}

} // namespace

#ifdef __APPLE__
graphc::Value executeMetal(const graphc::Value &request);
#endif

int main(int argc, char **argv) {
  try {
    restrictWorker();
    if (argc == 2 && std::string_view(argv[1]) == "--metal") {
      // Even an unavailable backend must consume the bounded request through
      // the supervisor's half-close. Unread input can reset a Unix socket and
      // discard the error reply. Check the worker pin before reporting support.
      std::string bytes;
      char buffer[8192];
      for (;;) {
        auto n = read(STDIN_FILENO, buffer, sizeof(buffer));
        if (n < 0 && errno == EINTR)
          continue;
        if (!n)
          break;
        if (n < 0 || bytes.size() + size_t(n) > MaxHeader)
          throw Error("protocol", "invalid accelerator request");
        bytes.append(buffer, size_t(n));
      }
      auto request = decode(bytes);
      if (request.at("worker") != implementation ||
          (request.at("format") != "graphc.metal/2" && request.at("format") != MetalGrid) ||
          request.object().size() != 7)
        throw Error("protocol", "accelerator implementation mismatch");
#ifdef __APPLE__
      auto result = executeMetal(request).object();
      result["worker"] = implementation;
      sendReply(encode(result));
#else
      throw Error("device_unavailable", "Metal execution requires macOS");
#endif
    }
    if (argc == 2 && std::string_view(argv[1]) == "--test-template")
      testTemplate();
    bool test = argc == 2 && std::string_view(argv[1]) == "--verification-test";
    bool profile = argc == 2 && std::string_view(argv[1]) == "--profile";
    gridMode = argc == 2 && std::string_view(argv[1]) == "--grid";
    if (argc != 1 && !test && !profile && !gridMode)
      throw Error("protocol", "unexpected worker arguments");
    execute(profile, test);
  } catch (const Error &error) {
    fail(error);
  } catch (const std::exception &error) {
    fail(Error("worker", error.what()));
  }
}
