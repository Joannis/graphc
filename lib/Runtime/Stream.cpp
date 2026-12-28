#include "Stream.h"
#include "HostProcess.h"
#include "graphc/Runtime/Protocol.h"
#include <algorithm>
#include <array>
#include <bit>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace graphc {
namespace {
using namespace protocol;
uint64_t number(std::string_view bytes) {
  if (bytes.size() == 8 && (std::endian::native == std::endian::little ||
                            std::endian::native == std::endian::big)) {
    uint64_t value;
    std::memcpy(&value, bytes.data(), 8);
    if constexpr (std::endian::native == std::endian::little)
      value = __builtin_bswap64(value);
    return value;
  }
  uint64_t value = 0;
  for (unsigned char c : bytes)
    value = (value << 8) | c;
  return value;
}
constexpr size_t prefix = PageMagic.size() + 8;
} // namespace

namespace detail {
StreamExchange::StreamExchange(StreamReader read, StreamOptions settings)
    : source(std::move(read)), options(settings) {
  if (!source || !options.chunkBytes || options.chunkBytes > MaxInputBytes ||
      options.inputLimit > MaxStreamBytes || options.outputLimit > MaxStreamBytes)
    throw Error(
        "limit",
        "expected a stream reader, a 1..16777216 byte chunk and at most 1 GiB per direction");
  writer.reset(std::tmpfile());
  if (!writer)
    throw Error("output", "cannot reserve private stream storage");
}

std::string StreamExchange::next(Deadline deadline) {
  std::string packet(PageMagic);
  packet.resize(prefix, 0);
  if (eof) {
    draining = true;
    return packet;
  }
  // Carry belongs to this page. Only the bytes already delivered to the
  // worker have been counted. A single extra byte distinguishes an input
  // at the exact limit from one that must be rejected.
  auto remaining = options.inputLimit - result.inputBytes;
  size_t used = carry.size();
  packet.resize(prefix + std::min(options.chunkBytes, remaining + 1));
  auto data = std::span(packet).subspan(prefix);
  std::copy(carry.begin(), carry.end(), data.begin());
  carry.clear();
  auto read = [&](std::span<char> part) {
    if (std::chrono::steady_clock::now() >= deadline)
      throw Error("timeout", "stream input exceeded the execution deadline");
    size_t n = source(part, deadline);
    if (n > part.size())
      throw Error("input", "stream source returned an invalid size");
    if (std::chrono::steady_clock::now() >= deadline)
      throw Error("timeout", "stream input exceeded the execution deadline");
    return n;
  };
  while (used < data.size() && !eof) {
    size_t n = read(data.subspan(used));
    if (used + n > remaining)
      throw Error("limit", "stream input exceeds byte limit");
    eof = !n;
    used += n;
  }
  if (options.lines && !eof) {
    std::string_view page(data.data(), used);
    auto last = page.rfind('\n');
    if (last == std::string_view::npos) {
      // A final unterminated line may fill the window exactly.
      char extra;
      if (read(std::span(&extra, 1)))
        throw Error("limit", "a record exceeds the stream chunk size");
      eof = true;
    } else {
      used = last + 1;
      carry.assign(page.substr(used));
    }
  }
  if (used) {
    if (result.chunks >= MaxStreamPages)
      throw Error("limit", "too many input chunks");
    ++result.chunks;
    result.inputBytes += used;
    input.update(std::string_view(data.data(), used));
  } else {
    draining = true;
  }
  packet.resize(prefix + used);
  for (unsigned j = 0; j < 8; ++j)
    packet[prefix - 1 - j] = static_cast<char>(used >> (j * 8));
  return packet;
}

std::optional<std::string> StreamExchange::accept(std::string_view bytes, Deadline deadline) {
  if (complete || !bytes.starts_with(StreamMagic))
    throw Error("worker", "unexpected stream request");
  bytes.remove_prefix(StreamMagic.size());
  constexpr std::string_view stamp = GRAPHC_WORKER_VERSION;
  if (bytes.size() < stamp.size() + StreamHeader)
    return std::nullopt;
  if (!bytes.starts_with(stamp))
    throw Error("worker", "stream implementation mismatch");
  bytes.remove_prefix(stamp.size());
  unsigned phase = static_cast<unsigned char>(bytes.front());
  auto index = number(bytes.substr(1, 8));
  auto length = number(bytes.substr(9, 8));
  bytes.remove_prefix(StreamHeader);
  if (length > MaxOutputBytes || bytes.size() > length ||
      (draining ? (phase != Drain && phase != Complete) || index != result.drains
                : phase != Pull || index != result.chunks || (!index && length)))
    throw Error("worker", "invalid stream page");
  if (length > options.outputLimit - result.outputBytes || result.drains >= MaxStreamPages)
    throw Error("limit", "stream output exceeds byte or page limit");
  if (bytes.size() != length)
    return std::nullopt;
  if (length) {
    if (std::fwrite(bytes.data(), 1, bytes.size(), writer.get()) != bytes.size() ||
        std::ferror(writer.get()))
      throw Error("output", "cannot buffer stream output");
    result.outputBytes += length;
    output.update(bytes);
  }
  if (draining)
    ++result.drains;
  complete = phase == Complete;
  return next(deadline);
}

StreamResult StreamExchange::finish(MemoryReport memory) {
  if (!complete || !draining || !eof)
    throw Error("worker", "stream ended without a final page");
  // A full buffered write can leave a sticky error. Validate the backing
  // length and close the writer before publishing even the first page.
  if (!writer || std::fflush(writer.get()) || std::ferror(writer.get()))
    throw Error("output", "cannot finalize stream output");
  int fd = ::fileno(writer.get());
  struct stat info{};
  if (fd < 0 || ::fstat(fd, &info) || info.st_size != static_cast<off_t>(result.outputBytes))
    throw Error("output", "stream output length mismatch");
  posix::Descriptor reader(::fcntl(fd, F_DUPFD_CLOEXEC, 3));
  if (reader.fd < 0 || std::fclose(writer.release()))
    throw Error("output", "cannot close stream output");
  auto *file = ::fdopen(reader.fd, "rb");
  if (!file)
    throw Error("output", "cannot open completed stream output");
  reader.fd = -1;
  result.spool = {file, &std::fclose};
  result.memory = memory;
  result.inputDigest = input.finish();
  result.outputDigest = output.finish();
  return std::move(result);
}
} // namespace detail

void StreamResult::read(std::span<char> bytes, size_t offset) const {
  if (!spool || offset > outputBytes || bytes.size() > outputBytes - offset)
    throw Error("range", "invalid stream output window");
  int fd = ::fileno(spool.get());
  if (fd < 0)
    throw Error("output", "invalid stream output descriptor");
  while (!bytes.empty()) {
    auto n = ::pread(fd, bytes.data(), bytes.size(), static_cast<off_t>(offset));
    if (n < 0 && errno == EINTR)
      continue;
    if (n <= 0)
      throw Error("output", "cannot read stream output");
    bytes = bytes.subspan(n);
    offset += n;
  }
}
void StreamResult::copy(const std::function<void(std::string_view)> &sink) const {
  std::array<char, 65536> bytes;
  for (size_t offset = 0; offset < outputBytes; offset += bytes.size()) {
    auto n = std::min(bytes.size(), outputBytes - offset);
    read(std::span(bytes).first(n), offset);
    sink(std::string_view(bytes.data(), n));
  }
}
Value StreamResult::page(size_t offset, size_t limit) const {
  if (!limit || limit > 32768 || offset > outputBytes)
    throw Error("range", "invalid stream output window");
  auto count = std::min(limit, outputBytes - offset);
  std::string bytes(count, 0);
  read(std::span(bytes), offset);
  Object out{{"bytes", outputBytes},
             {"digest", outputDigest.hex()},
             {"offset", offset},
             {"data", Input(std::move(bytes)).value()}};
  if (offset + count < outputBytes)
    out["next"] = offset + count;
  return out;
}
Value StreamResult::value() const {
  return Object{{"input", Object{{"digest", inputDigest.hex()}, {"bytes", inputBytes}}},
                {"output", page(0, 4096)},
                {"memory", memory.value()},
                {"stream", Object{{"chunks", chunks}, {"drains", drains}}}};
}
} // namespace graphc
