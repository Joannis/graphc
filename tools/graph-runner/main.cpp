#include "graphc/Lowering/Compiler.h"
#include "graphc/Runtime/Protocol.h"
#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdlib>
#include <llvm/ExecutionEngine/Orc/LLJIT.h>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/Support/TargetSelect.h>
#include <sys/resource.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif

namespace {
using namespace graphc;
using namespace graphc::protocol;

size_t currentCase = 0;
[[noreturn]] void respond(Object response) {
  response.emplace("worker", GRAPHC_WORKER_VERSION);
  auto bytes = encode(std::move(response));
  if (bytes.size() > MaxResponse)
    std::_Exit(2);
  std::string_view remaining(bytes);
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

extern "C" [[noreturn]] void graphc_fail(int64_t code, uint64_t hi, uint64_t lo) {
  NodeID id;
  for (int i = 0; i < 8; ++i) {
    id.bytes[i] = static_cast<uint8_t>(hi >> (56 - 8 * i));
    id.bytes[i + 8] = static_cast<uint8_t>(lo >> (56 - 8 * i));
  }
  const char *reason = code == 1   ? "division"
                       : code == 2 ? "assertion"
                       : code == 3 ? "depth"
                       : code == 4 ? "bounds"
                                   : "guard";
  respond(Object{{"error", reason},
                 {"case", currentCase},
                 {"message", std::string(reason) + " guard failed"},
                 {"node", id.str()}});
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

Array execute() {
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
  std::vector<std::array<int64_t, MaxParameters>> inputs(cases.size());
  for (size_t c = 0; c < cases.size(); ++c) {
    const auto &args = cases[c].array();
    if (args.size() > MaxParameters)
      throw Error("protocol", "too many arguments");
    for (size_t i = 0; i < args.size(); ++i)
      inputs[c][i] =
          std::holds_alternative<bool>(args[i].data) ? args[i].boolean() : args[i].integer();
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
  auto address = unwrap(jit->lookup(entrySymbol(entry)));
  using Entry =
      int64_t (*)(int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t);
  Array results;
  results.reserve(inputs.size());
  auto function = address.toPtr<Entry>();
  for (currentCase = 0; currentCase < inputs.size(); ++currentCase)
    results.emplace_back(std::apply(function, inputs[currentCase]));
  return results;
}
} // namespace

int main() {
  try {
    restrictWorker();
    respond(Object{{"values", execute()}});
  } catch (const Error &error) {
    respond(Object{{"error", error.code}, {"message", error.what()}, {"node", error.node}});
  } catch (const std::exception &error) {
    respond(Object{{"error", "worker"}, {"message", error.what()}, {"node", ""}});
  }
}
