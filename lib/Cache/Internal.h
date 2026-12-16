#pragma once

#include "graphc/Cache/Exchange.h"
#include <sodium.h>

namespace graphc::exchange {
using Path = CacheExchange::Path;

class File {
public:
  explicit File(int fd);
  File(const File &) = delete;
  ~File();
  int get() const { return fd; }
  size_t size(size_t limit, bool secret = false) const;
  void readAll(void *buffer, size_t count) const;
  void writeAll(std::string_view bytes) const;

private:
  int fd;
};

constexpr size_t MaxFile = 16 * 1024 * 1024;
constexpr uint64_t MaxBatch = 4ULL * 1024 * 1024 * 1024;

// Cache names are always lowercase digests. Never interpret remote data as a path.
class Directory {
public:
  explicit Directory(const Path &directory);
  std::string read(std::string_view domain, Digest key);
  Digest put(std::string_view domain, std::string_view data);
  uint64_t bytes() const { return used; }

private:
  File root;
  uint64_t used = 0;
  void charge(size_t size);
};

class Signer {
public:
  explicit Signer(const Path &key);
  ~Signer();
  Signer(const Signer &) = delete;
  Digest worker() const;
  std::string sign(std::string_view message) const;

private:
  std::array<unsigned char, crypto_sign_PUBLICKEYBYTES> pk;
  std::array<unsigned char, crypto_sign_SECRETKEYBYTES> sk;
};

Value authenticate(std::string_view envelope, Digest trusted);
} // namespace graphc::exchange
