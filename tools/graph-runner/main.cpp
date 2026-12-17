#include "Filter.h"
#include "graphc/Lowering/Compiler.h"
#include "graphc/Lowering/GuardCodes.h"
#include "graphc/Runtime/Protocol.h"
#include <algorithm>
#include <array>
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

[[noreturn]] void sendReply(std::string_view remaining) noexcept {
  if (remaining.size() > MaxResponse + MaxOutputBytes)
    std::_Exit(2);
  while (!remaining.empty()) {
    auto n = write(STDOUT_FILENO, remaining.data(), remaining.size());
    if (n < 0 && errno == EINTR)
      continue;
    if (n <= 0)
      std::_Exit(2);
    remaining.remove_prefix(static_cast<size_t>(n));
  }
  std::_Exit(0);
}

// After restricting the worker, both normal and guard exits use this fixed
// buffer and bypass JIT and allocator teardown.
constexpr std::string_view implementation = GRAPHC_WORKER_VERSION;
constexpr size_t tag = ReplyMagic.size() + implementation.size();
static_assert(tag + 3 + MaxCases * (MaxSlots + 1) * 8 <= MaxResponse);
static_assert(MaxCases <= 256 && tag + 20 <= MaxResponse && MaxExpressionOperations < 65536);
char response[MaxResponse + MaxOutputBytes];
size_t currentCase = 0;

void word(char *out, uint64_t bits) noexcept {
  for (size_t i = 0; i < 8; ++i)
    out[i] = static_cast<char>(bits >> (56 - 8 * i));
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
  std::string data;
  if (reads) {
    auto size = static_cast<uint64_t>(request.at("data").integer());
    if (!framed || size > MaxInputBytes)
      throw Error("protocol", "invalid input snapshot length");
    data = receive(size);
  }
  auto in = static_cast<uint64_t>(request.at("inputs").integer());
  auto out = static_cast<uint64_t>(request.at("outputs").integer());
  if (request.object().size() != 10 || (writes && !framed) ||
      in > (framed ? MaxSlots : MaxParameters) || !out || out > (framed ? MaxSlots : 1))
    throw Error("protocol", "invalid worker frame");
  for (const auto &row : cases) {
    if (row.array().size() != in)
      throw Error("protocol", "incorrect input width");
    for (const auto &item : row.array())
      (void)item.integer();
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
  check(jit->getMainJITDylib().define(llvm::orc::absoluteSymbols(std::move(runtime))));
  size_t remaining = MaxInput;
  for (const auto &size : sizes) {
    if (size.integer() <= 0 || static_cast<uint64_t>(size.integer()) > remaining)
      throw Error("protocol", "oversized object");
    remaining -= size.integer();
    auto bytes = receive(size.integer());
    check(jit->addObjectFile(llvm::MemoryBuffer::getMemBufferCopy(bytes, "graphc-unit")));
  }
  auto address = unwrap(jit->lookup(hostSymbol(entry, framed, {reads, writes})));
  using Entry =
      int64_t (*)(int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t);
  using Framed = void (*)(const int64_t *, int64_t *);
  using WithInput = void (*)(const int64_t *, int64_t *, const uint8_t *, uint64_t);
  using WithOutput = void (*)(const int64_t *, int64_t *, uint8_t *, uint64_t, uint64_t *);
  using WithIO = void (*)(const int64_t *, int64_t *, const uint8_t *, uint64_t, uint8_t *,
                          uint64_t, uint64_t *);
  // No bytes are sent to the supervisor before the entire batch succeeds.
  // Give every case the full semantic capacity even near the batch limit.
  std::unique_ptr<uint8_t[]> buffer;
  if (writes)
    buffer = std::make_unique<uint8_t[]>(MaxOutputBytes);
  size_t available = MaxOutputBytes;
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

  if (!worker::restrictExecution())
    fail(Error("isolation", "cannot install worker syscall filter"));
  for (currentCase = 0; currentCase < inputs.size(); ++currentCase) {
    // Full frames keep a mismatched request width within the allocation.
    const auto &input = inputs[currentCase];
    std::array<int64_t, MaxSlots> output{};
    uint64_t written = 0;
    if (reads && writes)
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
      word(cursor, static_cast<uint64_t>(output[j]));
      cursor += 8;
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
