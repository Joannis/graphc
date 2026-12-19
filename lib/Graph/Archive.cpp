#include "graphc/Graph/Archive.h"
#include "Hasher.h"
#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace graphc {
namespace {
using Path = std::filesystem::path;
struct CloseStream {
  void operator()(std::FILE *stream) const { std::fclose(stream); }
};
using Stream = std::unique_ptr<std::FILE, CloseStream>;
constexpr std::string_view Magic = "GCS\x01";
constexpr std::string_view WithExpressions = "GCS\x02";
constexpr size_t MaxNodes = 1'000'000;
constexpr size_t MaxFrame = 16 * 1024 * 1024;
constexpr size_t MaxSize = 4ULL * 1024 * 1024 * 1024;

[[noreturn]] void ioError() {
  int rc = errno;
  throw Error("archive_io", std::strerror(rc));
}

Stream openFile(const Path &path, bool write) {
  auto flags = write ? O_WRONLY | O_CREAT | O_EXCL : O_RDONLY | O_NONBLOCK;
  int fd = open(path.c_str(), flags | O_CLOEXEC | O_NOFOLLOW, 0600);
  if (fd < 0)
    ioError();
  Stream stream(fdopen(fd, write ? "wb" : "rb"));
  if (!stream) {
    auto rc = errno;
    close(fd);
    if (write)
      unlink(path.c_str());
    throw Error("archive_io", std::strerror(rc));
  }
  return stream;
}

std::string word(size_t n) {
  std::string bytes;
  for (int shift : {24, 16, 8, 0})
    bytes.push_back(static_cast<char>((n >> shift) & 255));
  return bytes;
}

std::string_view bytes(const auto &id) {
  return {reinterpret_cast<const char *>(id.bytes.data()), id.bytes.size()};
}

struct Writer {
  Path staging;
  Stream file;
  detail::Hasher hash{"snapshot-file"};
  size_t remaining = MaxSize;
  Writer() = default;
  explicit Writer(const Path &dest)
      : staging(dest.parent_path() / (".graphc-" + NodeID::random().str() + ".tmp")),
        file(openFile(staging, true)) {}
  ~Writer() {
    if (!staging.empty())
      unlink(staging.c_str());
  }
  void put(std::string_view data, bool content = true) {
    if (data.size() > remaining)
      throw Error("limit", "snapshot file exceeds 4 GiB");
    remaining -= data.size();
    if (content)
      hash.update(data);
    if (file && std::fwrite(data.data(), 1, data.size(), file.get()) != data.size())
      ioError();
  }
  void frame(std::string_view data) {
    if (data.size() > MaxFrame)
      throw Error("limit", "snapshot frame exceeds 16 MiB");
    put(word(data.size()));
    put(data);
  }
  Digest finish() {
    auto checksum = hash.finish();
    put(bytes(checksum), false);
    return checksum;
  }
  Digest publish(const Path &destination) {
    auto checksum = finish();
    if (std::fflush(file.get()) || fsync(fileno(file.get())) || std::fclose(file.release()))
      ioError();
    // Never replace an existing file or expose a partially written snapshot.
    if (link(staging.c_str(), destination.c_str()))
      ioError();
    return checksum;
  }
};

struct Reader {
  Stream file;
  detail::Hasher hash{"snapshot-file"};
  size_t remaining;
  explicit Reader(const Path &path) : file(openFile(path, false)) {
    struct stat s{};
    if (fstat(fileno(file.get()), &s))
      ioError();
    if (!S_ISREG(s.st_mode) || s.st_size < 0 || static_cast<uint64_t>(s.st_size) > MaxSize)
      throw Error("archive", "expected a regular snapshot file up to 4 GiB");
    remaining = static_cast<size_t>(s.st_size);
  }
  void get(void *dest, size_t count, bool content = true) {
    if (count > remaining)
      throw Error("archive", "truncated snapshot file");
    if (std::fread(dest, 1, count, file.get()) != count)
      throw Error("archive_io", "incomplete snapshot read");
    remaining -= count;
    if (content)
      hash.update({static_cast<const char *>(dest), count});
  }
  template <class T> T id(bool content = true) {
    T value;
    get(value.bytes.data(), value.bytes.size(), content);
    return value;
  }
  size_t number() {
    unsigned char data[4];
    get(data, sizeof(data));
    size_t n = 0;
    for (auto byte : data)
      n = (n << 8) | byte;
    return n;
  }
  std::string frame() {
    auto count = number();
    if (count > MaxFrame || count > remaining)
      throw Error("archive", "invalid snapshot record size");
    std::string value(count, '\0');
    get(value.data(), count);
    return value;
  }
  Digest finish(std::optional<Digest> expected) {
    auto digest = hash.finish();
    if (digest != id<Digest>(false) || (expected && digest != *expected))
      throw Error("archive_digest", "snapshot file checksum or pin mismatch");
    if (remaining || std::fgetc(file.get()) != EOF || std::ferror(file.get()))
      throw Error("archive", "trailing bytes or read error");
    return digest;
  }
};

void serialize(Writer &writer, const Snapshot &snapshot) {
  if (snapshot.size() > MaxNodes)
    throw Error("limit", "too many nodes in snapshot file");
  const auto &nodes = snapshot.nodes();
  bool annotated = std::ranges::any_of(
      nodes, [](const auto &entry) { return !entry.second->expressionIDs.empty(); });
  writer.put(annotated ? WithExpressions : Magic);
  writer.put(word(snapshot.size()));
  writer.put(bytes(snapshot.digest()));
  for (const auto &[id, node] : nodes) {
    writer.put(bytes(id));
    writer.frame(node->canonical());
    writer.frame(encode(node->bindingData()));
  }
}
} // namespace

Digest archiveDigest(const Snapshot &snapshot) {
  Writer writer;
  serialize(writer, snapshot);
  return writer.finish();
}

Digest writeArchive(const Snapshot &snapshot, const Path &destination) {
  Writer writer(destination);
  serialize(writer, snapshot);
  return writer.publish(destination);
}

ImportedArchive readArchive(Store &store, const Path &source, std::optional<Digest> expected,
                            std::string_view branch, ImportMode mode) {
  Reader input(source);
  char magic[Magic.size()];
  input.get(magic, sizeof(magic));
  auto format = std::string_view(magic, sizeof(magic));
  if (format != Magic && format != WithExpressions)
    throw Error("archive", "unsupported snapshot file");
  auto count = input.number();
  if (count > MaxNodes)
    throw Error("limit", "too many nodes in snapshot file");
  auto root = input.id<Digest>();
  auto tx = store.begin(branch);
  if (mode == ImportMode::Empty && tx.base().size())
    throw Error("conflict", "snapshot import requires an empty destination branch");
  std::vector<NodeID> members;
  size_t reused = 0, preserved = 0;
  bool annotated = false;
  std::optional<NodeID> previous;
  for (size_t i = 0; i < count; ++i) {
    auto id = input.id<NodeID>();
    if (previous && *previous >= id)
      throw Error("archive", "duplicate or out-of-order node ID", id.str());
    previous = id;
    auto revision = input.frame();
    auto binding = decode(input.frame());
    if (format == Magic)
      binding.object();
    auto node = Node::fromBytes(id, revision, std::move(binding));
    annotated |= !node.expressionIDs.empty();
    if (mode == ImportMode::Compose) {
      members.push_back(id);
      if (auto *local = tx.base().find(id)) {
        if (local->revision != node.revision)
          throw Error("conflict", "different revision already bound to this UUID", id.str());
        ++reused;
        preserved += local->metadata != node.metadata;
        continue;
      }
    }
    tx.putExact(node);
  }
  if (format == WithExpressions && !annotated)
    throw Error("archive", "expected expression bindings in version 2");
  auto digest = input.finish(expected);
  auto combined = tx.preview();
  // Check closure against the file's own UUID set. A dependency supplied
  // exclusively by the destination must never complete a partial archive.
  auto content = mode == ImportMode::Compose ? combined.subset(members) : combined;
  if (content.digest() != root)
    throw Error("archive_digest", "semantic snapshot digest mismatch");
  return {std::move(tx), digest, std::move(content), reused, preserved};
}
} // namespace graphc
