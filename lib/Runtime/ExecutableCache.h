#pragma once

#include "HostProcess.h"
#include "graphc/API/JSON.h"
#include "graphc/Graph/Identity.h"
#include <cerrno>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

namespace graphc::host {
namespace executable_cache {
using Path = std::filesystem::path;
using detail::posix::Descriptor;
inline constexpr size_t MaxBinary = 16 * 1024 * 1024;
inline constexpr size_t MaxRecord = MaxBinary + 256 * 1024;

// Stat fingerprints apply only to a local, operator-managed toolchain. Pin the
// path as well as the resolved inode so deleting, modifying or replacing a
// tool, SDK input or search directory changes the stamp. Absence is explicit.
inline Value localIdentity(const Path &path) {
  struct stat s{};
  if (stat(path.c_str(), &s)) {
    if (errno == ENOENT || errno == ENOTDIR)
      return {};
    throw Error("toolchain", "cannot identify host input");
  }
  if (!S_ISREG(s.st_mode) && !S_ISDIR(s.st_mode))
    throw Error("toolchain", "cannot identify special host input");
#ifdef __APPLE__
  auto changed = s.st_ctimespec;
  auto modified = s.st_mtimespec;
#else
  auto changed = s.st_ctim;
  auto modified = s.st_mtim;
#endif
  return Array{static_cast<uint64_t>(s.st_dev),
               static_cast<uint64_t>(s.st_ino),
               static_cast<uint64_t>(s.st_mode),
               static_cast<uint64_t>(s.st_size),
               changed.tv_sec,
               changed.tv_nsec,
               modified.tv_sec,
               modified.tv_nsec};
}

inline bool writeAll(int fd, std::string_view bytes) {
  while (!bytes.empty()) {
    auto count = write(fd, bytes.data(), bytes.size());
    if (count < 0 && errno == EINTR)
      continue;
    if (count <= 0)
      return false;
    bytes.remove_prefix(static_cast<size_t>(count));
  }
  return true;
}

struct Record {
  std::string bytes;
  Object inputs;
};

inline bool unchanged(const Object &inputs) {
  try {
    for (const auto &[path, stamp] : inputs)
      if (localIdentity(path) != stamp)
        return false;
    return true;
  } catch (const Error &) {
    return false;
  }
}

// Trust follows ownership, not a path string supplied by the graph. Use a
// directory descriptor for every entry operation and refuse writable or linked
// records. No cache inode reaches an exported executable.
class Cache {
public:
  explicit Cache(const Path &database) : directory(openStore(database)) {}
  explicit operator bool() const { return directory.fd >= 0; }

  std::optional<Record> get(const std::string &key) const {
    Descriptor file(
        openat(directory.fd, key.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    struct stat s{};
    if (file.fd < 0 || fstat(file.fd, &s) || !S_ISREG(s.st_mode) || s.st_uid != geteuid() ||
        s.st_nlink != 1 || (s.st_mode & 0377) || s.st_size <= 66 ||
        static_cast<uint64_t>(s.st_size) > MaxRecord)
      return {};
    std::string raw(static_cast<size_t>(s.st_size), '\0');
    for (size_t offset = 0; offset < raw.size();) {
      auto count = read(file.fd, raw.data() + offset, raw.size() - offset);
      if (count < 0 && errno == EINTR)
        continue;
      if (count <= 0)
        return {};
      offset += static_cast<size_t>(count);
    }
    auto payload = std::string_view(raw).substr(64);
    if (hash("graphc.native-cache-record/1", key + std::string(payload)).hex() !=
        std::string_view(raw).substr(0, 64))
      return {};
    auto delimiter = payload.find('\n');
    if (delimiter == std::string_view::npos || delimiter > MaxRecord - MaxBinary ||
        payload.size() - delimiter - 1 > MaxBinary)
      return {};
    try {
      auto inputs = parseJSON(payload.substr(0, delimiter)).object();
      if (unchanged(inputs))
        return Record{std::string(payload.substr(delimiter + 1)), std::move(inputs)};
    } catch (const Error &) {
      // Cached metadata is disposable. Ordinary input validation still runs.
    }
    return {};
  }

  void put(const std::string &key, std::string_view bytes, const Object &inputs) const try {
    if (bytes.empty() || bytes.size() > MaxBinary)
      return;
    auto payload = json(inputs) + '\n';
    if (payload.size() > MaxRecord - MaxBinary - 64)
      return;
    payload.append(bytes);
    auto checksum = hash("graphc.native-cache-record/1", key + payload).hex();
    auto temporary = ".stage-" + NodeID::random().str();
    Descriptor file(openat(directory.fd, temporary.c_str(),
                           O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600));
    if (file.fd < 0)
      return;
    if (writeAll(file.fd, checksum) && writeAll(file.fd, payload) && !fchmod(file.fd, 0400) &&
        !file.finish())
      (void)renameat(directory.fd, temporary.c_str(), directory.fd, key.c_str());
    (void)unlinkat(directory.fd, temporary.c_str(), 0);
  } catch (const Error &) {
    // Ineligible cache metadata cannot invalidate a published executable.
  }

private:
  static int privateChild(int parent, const std::string &name) {
    if (mkdirat(parent, name.c_str(), 0700) && errno != EEXIST)
      return -1;
    Descriptor dir(
        openat(parent, name.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    struct stat s{};
    if (dir.fd < 0 || fstat(dir.fd, &s) || s.st_uid != geteuid() || (s.st_mode & 077))
      return -1;
    return std::exchange(dir.fd, -1);
  }

  static int openStore(const Path &database) {
    const auto *home = std::getenv("HOME");
    const auto *xdg = std::getenv("XDG_CACHE_HOME");
    Path base;
    if (xdg && Path(xdg).is_absolute())
      base = xdg;
    else if (home && Path(home).is_absolute())
      base = Path(home) / ".cache";
    else
      return -1;
    std::error_code ec;
    auto store = std::filesystem::canonical(database, ec);
    if (ec)
      return -1;
    if (mkdir(base.c_str(), 0700) && errno != EEXIST)
      return -1;
    Descriptor root(open(base.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    struct stat s{};
    if (root.fd < 0 || fstat(root.fd, &s) || s.st_uid != geteuid() || (s.st_mode & 022))
      return -1;
    Descriptor cache(privateChild(root.fd, "graphc-native-v1"));
    if (cache.fd < 0)
      return -1;
    return privateChild(cache.fd, hash("graphc.native-cache-store/1", store.string()).hex());
  }

  Descriptor directory;
};
} // namespace executable_cache
} // namespace graphc::host
