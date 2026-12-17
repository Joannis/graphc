#include "Filter.h"
#include "Transfers.h"
#include "graphc/Lowering/Compiler.h"
#include "graphc/Lowering/GuardCodes.h"
#include "graphc/Runtime/Protocol.h"
#include <algorithm>
#include <array>
#include <bit>
#include <cerrno>
#include <cstdlib>
#include <llvm/ExecutionEngine/Orc/LLJIT.h>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/Support/TargetSelect.h>
#include <memory>
#include <sys/resource.h>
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
size_t currentCase = 0;
size_t calls = 0;

void word(char *out, uint64_t bits) noexcept {
  for (size_t i = 0; i < 8; ++i)
    out[i] = static_cast<char>(bits >> (56 - 8 * i));
}

// In addition to guards and the arena bridge, external objects may import
// this bridge. No system allocation, resolution or provider code after filtering.
extern "C" void graphc_external(uint64_t hi, uint64_t lo, uint64_t site, uint64_t in,
                                uint64_t out, int64_t *frame) noexcept {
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
  for (size_t i = 0; i < in; ++i)
    word(header + CallHeader + i * 8, frame[4 + i]);
  sendBytes({request, tag + CallHeader + in * 8});

  constexpr auto prefix = ResultMagic.size() + 1;
  char reply[prefix + MaxSlots * 8];
  size_t remaining = prefix + out * 8;
  auto *cursor = reply;
  while (remaining) {
    auto n = read(STDIN_FILENO, cursor, remaining);
    if (n < 0 && errno == EINTR)
      continue;
    if (n <= 0 || static_cast<size_t>(n) > remaining)
      std::_Exit(2);
    cursor += n;
    remaining -= static_cast<size_t>(n);
  }
  if (std::string_view(reply, ResultMagic.size()) != ResultMagic ||
      static_cast<unsigned char>(reply[prefix - 1]) != out)
    std::_Exit(2);
  for (size_t i = 0; i < out; ++i) {
    uint64_t bits = 0;
    for (size_t j = 0; j < 8; ++j)
      bits = (bits << 8) | static_cast<unsigned char>(reply[prefix + i * 8 + j]);
    frame[i] = std::bit_cast<int64_t>(bits);
  }
}

extern "C" [[noreturn]] void graphc_fail(int64_t code, uint64_t hi, uint64_t lo,
                                         uint64_t site) noexcept {
  if (guardReason(code).empty() || site > MaxExpressionOperations)
    std::_Exit(2);
  response[tag] = static_cast<char>(code);
  response[tag + 1] = static_cast<char>(currentCase);
  word(response + tag + 2, hi);
  word(response + tag + 10, lo);
  response[tag + 18] = static_cast<char>(site >> 8);
  response[tag + 19] = static_cast<char>(site);
  sendReply({response, tag + 20});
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
  limit(RLIMIT_CPU, 3);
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

[[noreturn]] void execute() {
  size_t length = 0;
  for (unsigned char byte : receive(4))
    length = (length << 8) | byte;
  if (length > MaxHeader)
    throw Error("protocol", "oversized header");
  auto request = decode(receive(length));
  if (request.at("version").integer() != Version ||
      request.at("worker").string() != GRAPHC_WORKER_VERSION)
    throw Error("protocol", "execution worker implementation mismatch");
  const auto &cases = request.at("cases").array();
  const auto &sizes = request.at("sizes").array();
  NodeID entry = NodeID::parse(request.at("entry").string());
  if (cases.empty() || cases.size() > MaxCases || sizes.empty() || sizes.size() > MaxUnits)
    throw Error("protocol", "invalid worker header");
  const bool framed = request.at("framed").boolean();
  const bool reads = !request.at("data").isNull();
  const bool writes = request.at("writes").boolean();
  const bool external = request.at("external").boolean();
  std::string data;
  if (reads) {
    auto size = static_cast<uint64_t>(request.at("data").integer());
    if (!framed || size > MaxInputBytes)
      throw Error("protocol", "invalid input snapshot length");
    data = receive(size);
  }
  auto in = static_cast<uint64_t>(request.at("inputs").integer());
  auto out = static_cast<uint64_t>(request.at("outputs").integer());
  if (request.object().size() != 12 ||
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
  auto arguments = receive(transfers.bytes);
  std::unique_ptr<uint8_t[]> region;
  if (transfers.budget) {
    region.reset(new (std::nothrow) uint8_t[transfers.budget]);
    if (!region)
      throw Error("allocation", "cannot reserve worker memory", entry.str());
  }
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
  if (transfers.active)
    runtime[jit->mangleAndIntern("graphc_memory")] = llvm::orc::ExecutorSymbolDef(
        llvm::orc::ExecutorAddr::fromPtr(&graphc_memory),
        llvm::JITSymbolFlags::Exported | llvm::JITSymbolFlags::Callable);
  if (external)
    runtime[jit->mangleAndIntern("graphc_external")] = llvm::orc::ExecutorSymbolDef(
        llvm::orc::ExecutorAddr::fromPtr(&graphc_external),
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
  auto address =
      unwrap(jit->lookup(hostSymbol(entry, framed, {reads, writes, transfers.active})));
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
  std::unique_ptr<uint8_t[]> buffer;
  if (writes)
    buffer = std::make_unique<uint8_t[]>(MaxOutputBytes);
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
  std::copy(ReplyMagic.begin(), ReplyMagic.end(), response);
  std::copy(implementation.begin(), implementation.end(), response + ReplyMagic.size());
  response[tag] = 0;
  response[tag + 1] = static_cast<char>(cases.size() - 1);
  response[tag + 2] = static_cast<char>(out);
  auto *cursor = response + tag + 3;
  std::vector<std::array<int64_t, MaxSlots>> inputs(cases.size());
  for (size_t i = 0; i < cases.size(); ++i)
    for (size_t j = 0; j < in; ++j)
      inputs[i][j] = cases[i].array()[j].integer();

  if (!worker::restrictExecution(external))
    fail(Error("isolation", "cannot install worker syscall filter"));
  for (currentCase = 0; currentCase < inputs.size(); ++currentCase) {
    // Full frames keep a mismatched request width within the allocation.
    auto &input = inputs[currentCase];
    std::array<int64_t, MaxSlots> output{};
    uint64_t written = 0;
    GCMemory m{};
    if (transfers.active) {
      require(graphc_init(&m, region.get(), transfers.budget,
                          reinterpret_cast<const uint8_t *>(data.data()), data.size(),
                          buffer.get(), writes ? MaxOutputBytes : 0, &written));
      require(transfers.import(
          m, currentCase, reinterpret_cast<const uint8_t *>(arguments.data()), input.data()));
      address.toPtr<WithMemory>()(input.data(), output.data(), m.input, m.length, m.sink,
                                  m.capacity, m.written, &m);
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
    else if (framed)
      address.toPtr<Framed>()(input.data(), output.data());
    else {
      std::array<int64_t, MaxParameters> scalars{};
      std::copy_n(input.begin(), MaxParameters, scalars.begin());
      output[0] = std::apply(address.toPtr<Entry>(), scalars);
    }
    for (size_t j = 0; j < out; ++j) {
      // The private return ticket is never sent back.
      word(cursor, transfers.result ? 0 : static_cast<uint64_t>(output[j]));
      cursor += 8;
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
} // namespace

int main() {
  try {
    restrictWorker();
    execute();
  } catch (const Error &error) {
    fail(error);
  } catch (const std::exception &error) {
    fail(Error("worker", error.what()));
  }
}
