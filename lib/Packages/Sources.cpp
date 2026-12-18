#include "graphc/Packages/Sources.h"
#include "../Runtime/Process.h"
#include "Files.h"
#include "graphc/API/JSON.h"
#include <algorithm>
#include <cerrno>
#include <charconv>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace graphc::packages {
namespace {
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
constexpr size_t MaxIndex = 1024 * 1024;
constexpr size_t MaxSource = 256 * 1024 * 1024;
constexpr size_t MaxReleases = 1024;

std::string artifactName(Digest id) { return id.hex() + ".gcp"; }
std::string indexName(Digest id) { return id.hex() + ".index.json"; }

struct File {
  int fd;
  explicit File(int fd) : fd(fd) {}
  File(const File &) = delete;
  ~File() {
    if (fd >= 0)
      close(fd);
  }
};

std::optional<std::string> existing(const fs::path &path, size_t limit) {
  File input(open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
  if (input.fd < 0 && errno == ENOENT)
    return {};
  struct stat info{};
  if (input.fd < 0 || fstat(input.fd, &info) || !S_ISREG(info.st_mode) || info.st_size < 0 ||
      static_cast<uint64_t>(info.st_size) > limit)
    throw Error("package_file",
                "expected a bounded regular package file: " + path.filename().string());
  std::string bytes;
  bytes.reserve(info.st_size);
  for (;;) {
    char buffer[16384];
    auto count = ::read(input.fd, buffer, sizeof(buffer));
    if (count < 0 && errno == EINTR)
      continue;
    if (count < 0 || bytes.size() + static_cast<size_t>(count) > limit)
      throw Error("package_file", "unreadable or oversized package file");
    if (count == 0)
      return bytes;
    bytes.append(buffer, static_cast<size_t>(count));
  }
}

std::string load(const fs::path &path, size_t limit) {
  if (auto bytes = existing(path, limit))
    return std::move(*bytes);
  throw Error("package_file", "missing package file: " + path.filename().string());
}

void prepare(const fs::path &directory) {
  std::error_code error;
  fs::create_directories(directory, error);
  if (error || !fs::is_directory(directory, error))
    throw Error("package_file", "cannot create package store");
}

// Link a complete temporary file without replacing an existing object.
// Concurrent writers can race only to install identical bytes.
void persist(const fs::path &path, std::string_view bytes,
             const std::optional<std::string> *previous = nullptr) {
  std::string temp = (path.parent_path() / ".graphc-object-XXXXXX").string();
  File output(mkstemp(temp.data()));
  if (output.fd < 0)
    throw Error("package_file", "cannot create temporary package object");
  struct Cleanup {
    const std::string &name;
    ~Cleanup() { unlink(name.c_str()); }
  } cleanup{temp};
  auto remaining = bytes;
  while (!remaining.empty()) {
    auto count = ::write(output.fd, remaining.data(), remaining.size());
    if (count < 0 && errno == EINTR)
      continue;
    if (count <= 0)
      throw Error("package_file", "cannot write package object");
    remaining.remove_prefix(static_cast<size_t>(count));
  }
  if (fsync(output.fd) || close(std::exchange(output.fd, -1)))
    throw Error("package_file", "cannot flush package object");
  if (previous && *previous) {
    if (existing(path, (*previous)->size()) != *previous)
      throw Error("conflict", "workspace file changed: " + path.filename().string());
    if (::rename(temp.c_str(), path.c_str()))
      throw Error("package_file", "cannot replace workspace file");
    return;
  }
  if (::link(temp.c_str(), path.c_str()) == 0)
    return;
  if (errno != EEXIST)
    throw Error("package_file", "cannot install package object");
  if (previous)
    throw Error("conflict", "workspace file already exists: " + path.filename().string());
  if (load(path, bytes.size()) != bytes)
    throw Error("package_digest", "existing content-addressed file differs");
}

bool before(const Release &a, const Release &b) {
  if (a.manifest.name != b.manifest.name)
    return a.manifest.name < b.manifest.name;
  return a.manifest.version.precedence(b.manifest.version) > 0;
}

std::string serialize(const std::vector<Release> &releases) {
  Array entries;
  for (const auto &release : releases)
    entries.push_back(release.value());
  auto bytes =
      json(Object{{"format", Index::Format}, {"packages", std::move(entries)}}) + "\n";
  if (bytes.size() > MaxIndex)
    throw Error("limit", "package index exceeds 1 MiB");
  return bytes;
}

std::vector<Release> parseIndex(std::string_view bytes, Digest expected) {
  if (hash("package-index/1", bytes) != expected)
    throw Error("package_digest", "untrusted index digest");
  auto value = parseJSON(bytes);
  const auto &items = value.at("packages").array();
  if (value.at("format").string() != Index::Format || items.size() > MaxReleases)
    throw Error("package_index", "expected graphc.index/1 with up to 1024 releases");
  std::vector<Release> result;
  for (const auto &entry : items) {
    auto release = Release::parse(entry);
    if (!result.empty() && !before(result.back(), release))
      throw Error("package_index", "duplicate or unordered package index entry");
    result.push_back(std::move(release));
  }
  if (serialize(result) != bytes)
    throw Error("package_index", "expected canonical package index");
  return result;
}

void check(Digest expected, std::string_view bytes) {
  if (hash("package-artifact/1", bytes) != expected)
    throw Error("package_digest", "corrupt package artifact " + expected.hex());
}

bool alphanumeric(char c) {
  return ('A' <= c && c <= 'Z') || ('a' <= c && c <= 'z') || ('0' <= c && c <= '9');
}

std::string remoteBase(std::string_view address, bool loopback) {
  bool local = address.starts_with("http://");
  if (address.size() > 2048 || !(address.starts_with("https://") || (local && loopback)))
    throw Error("package_source", "remote package sources require HTTPS");
  auto rest = address.substr(local ? 7 : 8);
  auto end = rest.find('/');
  auto authority = rest.substr(0, end);
  auto colon = authority.find(':');
  auto host = authority.substr(0, colon);
  if (host.empty() || !alphanumeric(host.front()) || !alphanumeric(host.back()) ||
      !std::all_of(host.begin(), host.end(),
                   [](char c) { return alphanumeric(c) || c == '.' || c == '-'; }) ||
      (local && (host != "127.0.0.1" || colon == authority.npos)))
    throw Error("package_source", "invalid package host");
  if (colon != authority.npos) {
    auto port = authority.substr(colon + 1);
    unsigned value = 0;
    auto parsed = std::from_chars(port.data(), port.data() + port.size(), value);
    if (parsed.ec != std::errc{} || parsed.ptr != port.data() + port.size() || value == 0 ||
        value > 65535)
      throw Error("package_source", "invalid package port");
  }
  if (end != rest.npos) {
    auto path = rest.substr(end);
    if (!std::all_of(path.begin(), path.end(),
                     [](char c) {
                       return alphanumeric(c) || c == '/' || c == '.' || c == '-' ||
                              c == '_' || c == '~';
                     }) ||
        path.find("/../") != path.npos || path.ends_with("/.."))
      throw Error("package_source", "invalid package registry path");
  }
  return std::string(address) + (address.ends_with('/') ? "" : "/");
}

std::string download(const std::string &base, const std::string &file, size_t limit,
                     detail::Deadline deadline) {
  std::string protocol = base.starts_with("https://") ? "=https" : "=http";
  std::string result;
  try {
    result = detail::supervise(
        detail::ProcessKind::Provider,
        {"/usr/bin/curl", "-q", "--silent", "--fail", "--globoff", "--noproxy", "*",
         "--proto", protocol, "--connect-timeout", "10", "--max-time", "30", "--max-filesize",
         std::to_string(limit), "--write-out", "%{http_code}", "--url", base + file},
        {}, deadline, limit + 3);
  } catch (const Error &e) {
    throw Error("package_fetch", "failed to download " + file + " (" + e.code + ")");
  }
  if (!result.ends_with("200"))
    throw Error("package_fetch", "expected HTTP 200 for " + file);
  result.resize(result.size() - 3);
  return result;
}
} // namespace

std::optional<std::string> internal::readFile(const fs::path &path, size_t limit) {
  return existing(path, limit);
}

void internal::replaceFile(const fs::path &path, const std::optional<std::string> &previous,
                           std::string_view contents) {
  persist(path, contents, &previous);
}

Sources Sources::open(const Value &config, const fs::path &base) {
  const auto &sources = config.at("sources").array();
  if (config.object().size() != 2 || config.at("format").string() != Format ||
      sources.empty() || sources.size() > 16)
    throw Error("package_source", "expected graphc.sources/1 with 1..16 reviewed indexes");
  Sources result;
  for (const auto &source : sources) {
    const auto &path = source.at("directory").string();
    auto expected = Digest::parse(source.at("index").string());
    if (source.object().size() != 2 || path.empty() || path.find('\0') != path.npos ||
        path.find("://") != path.npos)
      throw Error("package_source", "expected a local package directory and index digest");
    auto directory = fs::absolute(base / path);
    auto releases = parseIndex(load(directory / indexName(expected), MaxIndex), expected);
    for (auto &item : releases) {
      auto [it, added] =
          result.paths.emplace(item.digest, directory / artifactName(item.digest));
      if (!added)
        throw Error("package_source", "duplicate artifact across configured sources");
      result.entries.push_back(std::move(item));
    }
  }
  validateCatalog(result.entries);
  return result;
}

std::string Sources::read(Digest digest) const {
  auto found = paths.find(digest);
  if (found == paths.end())
    throw Error("package_source", "artifact not in trusted catalog");
  auto bytes = load(found->second, MaxArtifactBytes);
  check(digest, bytes);
  return bytes;
}

Value Index::config(const fs::path &directory) const {
  return Object{{"format", Sources::Format},
                {"sources", Array{Object{{"directory", fs::absolute(directory).string()},
                                         {"index", digest.hex()}}}}};
}

void storeArtifact(const fs::path &directory, const Artifact &artifact) {
  check(artifact.release.digest, artifact.bytes);
  if (Artifact::inspect(artifact.bytes).value() != artifact.release.value())
    throw Error("package_digest", "artifact description does not match contents");
  prepare(directory);
  persist(directory / artifactName(artifact.release.digest), artifact.bytes);
}

static Index writeIndex(const fs::path &directory, std::vector<Release> entries) {
  validateCatalog(entries);
  std::sort(entries.begin(), entries.end(), before);
  auto bytes = serialize(entries);
  Index result{hash("package-index/1", bytes), entries.size()};
  (void)parseIndex(bytes, result.digest);
  persist(directory / indexName(result.digest), bytes);
  return result;
}

Index storeCatalog(const fs::path &directory, std::span<const Artifact> artifacts) {
  if (artifacts.size() > MaxReleases)
    throw Error("limit", "at most 1024 releases in an index");
  std::vector<Release> entries;
  size_t remaining = MaxSource;
  for (const auto &artifact : artifacts) {
    if (artifact.bytes.size() > remaining)
      throw Error("limit", "package source exceeds 256 MiB");
    remaining -= artifact.bytes.size();
    entries.push_back(artifact.release);
  }
  prepare(directory);
  for (const auto &artifact : artifacts)
    storeArtifact(directory, artifact);
  return writeIndex(directory, std::move(entries));
}

Index indexDirectory(const fs::path &directory) try {
  std::vector<Release> entries;
  size_t remaining = MaxSource;
  for (const auto &file : fs::directory_iterator(directory)) {
    if (file.path().extension() != ".gcp")
      continue;
    if (entries.size() == MaxReleases)
      throw Error("limit", "at most 1024 releases in an index");
    auto bytes = load(file.path(), std::min(remaining, MaxArtifactBytes));
    remaining -= bytes.size();
    auto item = Artifact::inspect(bytes);
    if (file.path().filename() != artifactName(item.digest))
      throw Error("package_digest", "artifact filename differs from digest");
    entries.push_back(std::move(item));
  }
  return writeIndex(directory, std::move(entries));
} catch (const fs::filesystem_error &) {
  throw Error("package_file", "cannot enumerate local package directory");
}

Index fetch(std::string_view source, Digest expected, const fs::path &directory,
            bool allowLoopback) {
  if (source.empty() || source.find('\0') != source.npos)
    throw Error("package_source", "missing or invalid package registry");
  std::string remote;
  if (source.find("://") != source.npos)
    remote = remoteBase(source, allowLoopback);
  else if (allowLoopback)
    throw Error("package_source", "loopback option requires a remote source");
  auto deadline = Clock::now() + std::chrono::seconds(120);
  auto retrieve = [&](const std::string &file, size_t limit) {
    if (remote.empty())
      return load(fs::path(source) / file, limit);
    return download(remote, file, limit, deadline);
  };
  auto index = retrieve(indexName(expected), MaxIndex);
  auto releases = parseIndex(index, expected);
  prepare(directory);
  size_t remaining = MaxSource;
  for (const auto &entry : releases) {
    auto file = artifactName(entry.digest);
    auto limit = std::min(MaxArtifactBytes, remaining);
    auto cached = existing(directory / file, limit);
    auto bytes = cached ? std::move(*cached) : retrieve(file, limit);
    remaining -= bytes.size();
    check(entry.digest, bytes);
    if (Artifact::inspect(bytes).value() != entry.value())
      throw Error("package_digest", "manifest disagrees with trusted package index");
    if (!cached)
      persist(directory / file, bytes);
  }
  // An interrupted download can leave reusable objects but no new trusted index.
  persist(directory / indexName(expected), index);
  return {expected, releases.size()};
}
} // namespace graphc::packages
