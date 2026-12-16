#include "Internal.h"
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace graphc::exchange {
namespace {
[[noreturn]] void ioError() {
  int rc = errno;
  throw Error("cache_io", std::strerror(rc));
}
} // namespace

File::File(int raw) : fd(raw) {
  if (fd < 0)
    ioError();
}
File::~File() { close(fd); }

size_t File::size(size_t limit, bool secret) const {
  struct stat s{};
  if (fstat(fd, &s))
    ioError();
  if (!S_ISREG(s.st_mode) || s.st_size < 0 || static_cast<uint64_t>(s.st_size) > limit)
    throw Error("cache_io", "expected a bounded regular file");
  if (secret && (s.st_uid != geteuid() || (s.st_mode & 0077) != 0))
    throw Error("signer", "signing key must be owner-only and owned by this user");
  return static_cast<size_t>(s.st_size);
}

void File::readAll(void *buffer, size_t count) const {
  auto *data = static_cast<unsigned char *>(buffer);
  while (count) {
    auto n = read(fd, data, count);
    if (n < 0 && errno == EINTR)
      continue;
    if (n < 0)
      ioError();
    if (n == 0)
      throw Error("cache_io", "truncated file");
    data += n;
    count -= static_cast<size_t>(n);
  }
}
void File::writeAll(std::string_view data) const {
  while (!data.empty()) {
    auto n = write(fd, data.data(), data.size());
    if (n < 0 && errno == EINTR)
      continue;
    if (n <= 0)
      ioError();
    data.remove_prefix(static_cast<size_t>(n));
  }
  if (fsync(fd))
    ioError();
}

Directory::Directory(const Path &directory)
    : root(open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW)) {}

void Directory::charge(size_t size) {
  if (size > MaxFile || size > MaxBatch - used)
    throw Error("cache_limit", "cache transfer is too large");
  used += size;
}
std::string Directory::read(std::string_view domain, Digest key) {
  File object(
      openat(root.get(), key.hex().c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
  auto size = object.size(MaxFile);
  charge(size);
  std::string bytes(size, '\0');
  object.readAll(bytes.data(), size);
  if (hash(domain, bytes) != key)
    throw Error("cache_digest", "remote content digest mismatch");
  return bytes;
}

Digest Directory::put(std::string_view domain, std::string_view data) {
  charge(data.size());
  auto key = hash(domain, data);
  auto filename = key.hex();
  // Publish a fully written object without ever replacing another writer's entry.
  auto temporary = ".graphc-" + NodeID::random().str();
  File object(openat(root.get(), temporary.c_str(),
                     O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0644));
  struct Remove {
    int directory;
    const std::string &name;
    ~Remove() { unlinkat(directory, name.c_str(), 0); }
  } remove{root.get(), temporary};
  object.writeAll(data);
  if (linkat(root.get(), temporary.c_str(), root.get(), filename.c_str(), 0)) {
    if (errno != EEXIST)
      ioError();
    // An existing object must be intact. Charge it just once.
    used -= data.size();
    if (read(domain, key) != data)
      throw Error("cache_digest", "conflicting remote content");
  }
  return key;
}

} // namespace graphc::exchange
