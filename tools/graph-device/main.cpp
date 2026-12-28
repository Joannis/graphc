#include "Device.h"
#include "graphc/Runtime/DeviceProtocol.h"
#include "graphc/Runtime/Protocol.h"
#include "graphc/Semantics/Function.h"
#include <algorithm>
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <sys/resource.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif

namespace {
using namespace graphc;
using namespace graphc::protocol;
constexpr std::string_view Backend = GRAPHC_DEVICE_BACKEND;

void limit(int resource, rlim_t amount) {
  rlimit current{};
  if (getrlimit(resource, &current) < 0)
    throw Error("isolation", "cannot read accelerator resource limit");
  auto bound = std::min(amount, current.rlim_cur);
  rlimit selected{bound, bound};
  if (setrlimit(resource, &selected) < 0)
    throw Error("isolation", "cannot set accelerator resource limit");
}

void restrictDevice() {
  limit(RLIMIT_CORE, 0);
  limit(RLIMIT_CPU, 30);
  limit(RLIMIT_FSIZE, 64 * 1024 * 1024);
  limit(RLIMIT_NOFILE, 256);
  if (std::signal(SIGXFSZ, SIG_IGN) == SIG_ERR || chdir("/") < 0)
    throw Error("isolation", "cannot configure accelerator worker");
#ifdef __linux__
  if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) < 0)
    throw Error("isolation", "cannot set accelerator no-new-privileges");
#endif
}

std::string receive() {
  std::string bytes;
  char buffer[8192];
  for (;;) {
    auto n = read(STDIN_FILENO, buffer, sizeof(buffer));
    if (n < 0 && errno == EINTR)
      continue;
    if (!n)
      return bytes;
    if (n < 0 || bytes.size() + size_t(n) > MaxHeader)
      throw Error("protocol", "invalid accelerator request size");
    bytes.append(buffer, size_t(n));
  }
}

device::Batch batch(const Value &request) {
  if (request.object().size() != 9 || request.at("format") != DeviceBatch ||
      request.at("worker") != GRAPHC_DEVICE_VERSION || request.at("backend") != Backend)
    throw Error("protocol", "accelerator implementation mismatch");
  auto &source = request.at("source").string();
  auto rows = request.at("threads").unsignedInteger();
  auto output = request.at("output_words").unsignedInteger();
  bool grid = request.at("grid").boolean();
  auto &widths = request.at("input_words").array();
  auto &columns = request.at("columns").array();
  bool scalar = grid || Backend == "qnn";
  if (source.empty() || source.size() > 512 * 1024 ||
      source.find('\0') != std::string::npos || !rows || rows > (grid ? MaxGrid : MaxCases) ||
      !output || output > MaxSlots || (scalar && output != 1) || widths.empty() ||
      widths.size() > MaxParameters || columns.size() != widths.size())
    throw Error("protocol", "invalid accelerator batch shape");
  device::Batch result{
      source, static_cast<uint32_t>(rows), static_cast<uint32_t>(output), {}};
  size_t total = 0;
  for (size_t i = 0; i < columns.size(); ++i) {
    auto width = widths[i].unsignedInteger();
    auto &column = columns[i].array();
    if (!width || width > MaxSlots - total || (scalar && width != 1) ||
        column.size() != width * rows)
      throw Error("protocol", "invalid accelerator column shape");
    total += width;
    auto &words = result.inputs.emplace_back();
    words.reserve(column.size());
    for (auto &value : column) {
      auto word = value.unsignedInteger();
      if (word > UINT32_MAX)
        throw Error("protocol", "invalid accelerator column word");
      words.push_back(static_cast<uint32_t>(word));
    }
  }
  return result;
}

int send(int fd, Object reply) {
  reply["worker"] = GRAPHC_DEVICE_VERSION;
  reply["backend"] = Backend;
  auto bytes = encode(reply);
  if (bytes.size() > MaxResponse)
    return 2;
  std::string_view rest = bytes;
  while (!rest.empty()) {
    auto n = write(fd, rest.data(), rest.size());
    if (n < 0 && errno == EINTR)
      continue;
    if (n <= 0)
      return 2;
    rest.remove_prefix(static_cast<size_t>(n));
  }
  return 0;
}

struct ReplyChannel {
  int fd = fcntl(STDOUT_FILENO, F_DUPFD_CLOEXEC, 3);
  ~ReplyChannel() {
    if (fd >= 0)
      close(fd);
  }
};
} // namespace

int main(int argc, char **) {
  // Some SDKs log to stdout, including deferred stdio flushes on exit.
  // Keep the supervisor's reply descriptor separate from vendor diagnostics.
  ReplyChannel channel;
  if (channel.fd < 0 || dup2(STDERR_FILENO, STDOUT_FILENO) < 0)
    return 2;
  try {
    restrictDevice();
    if (argc != 1)
      throw Error("protocol", "unexpected accelerator worker arguments");
    auto request = batch(decode(receive()));
    device::Cleanup cleanup{};
    auto result = device::execute(request, cleanup);
    if (!cleanup.failed.empty())
      throw Error("device",
                  std::string(cleanup.failed) + " failed during accelerator cleanup");
    if (result.name.empty() || result.words.size() != request.rows * request.outputWidth)
      throw Error("device", "device returned an invalid result shape");
    Array words(result.words.begin(), result.words.end());
    return send(channel.fd, {{"format", DeviceBatch},
                             {"device", std::move(result.name)},
                             {"threads", request.rows},
                             {"group", Backend == "qnn" ? 0u : DeviceGroup},
                             {"words", std::move(words)}});
  } catch (const Error &error) {
    return send(channel.fd, {{"error", error.code}, {"message", error.what()}});
  } catch (const std::exception &error) {
    return send(channel.fd, {{"error", "worker"}, {"message", error.what()}});
  }
}
