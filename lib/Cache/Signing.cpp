#include "Internal.h"
#include <fcntl.h>

namespace graphc {
namespace exchange {
namespace {
constexpr std::string_view KeyMagic = "GCK\x01";

void initialize() {
  if (sodium_init() < 0)
    throw Error("signer", "cannot initialize libsodium");
}

struct Seed {
  std::array<unsigned char, KeyMagic.size() + crypto_sign_SEEDBYTES> data{};
  ~Seed() { sodium_memzero(data.data(), data.size()); }
  auto bytes() { return data.data() + KeyMagic.size(); }
  std::string_view view() const {
    return {reinterpret_cast<const char *>(data.data()), data.size()};
  }
};

auto raw(std::string_view s) { return reinterpret_cast<const unsigned char *>(s.data()); }
} // namespace

Signer::Signer(const Path &key) {
  initialize();
  File file(open(key.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
  Seed seed;
  if (file.size(seed.data.size(), true) != seed.data.size())
    throw Error("signer", "malformed signing key");
  file.readAll(seed.data.data(), seed.data.size());
  if (!seed.view().starts_with(KeyMagic) ||
      crypto_sign_seed_keypair(pk.data(), sk.data(), seed.bytes()) != 0)
    throw Error("signer", "invalid worker key");
}
Signer::~Signer() { sodium_memzero(sk.data(), sk.size()); }
Digest Signer::worker() const {
  return hash("worker-ed25519", {reinterpret_cast<const char *>(pk.data()), pk.size()});
}

std::string Signer::sign(std::string_view message) const {
  std::array<unsigned char, crypto_sign_BYTES> signature;
  if (crypto_sign_detached(signature.data(), nullptr, raw(message), message.size(),
                           sk.data()) != 0)
    throw Error("signer", "cannot sign cache manifest");
  std::string result(reinterpret_cast<const char *>(pk.data()), pk.size());
  result.append(reinterpret_cast<const char *>(signature.data()), signature.size());
  result.append(message);
  return result;
}

Value authenticate(std::string_view envelope, Digest trusted) {
  initialize();
  constexpr auto offset = crypto_sign_PUBLICKEYBYTES + crypto_sign_BYTES;
  if (envelope.size() <= offset)
    throw Error("attestation", "truncated cache attestation");
  auto pk = envelope.substr(0, crypto_sign_PUBLICKEYBYTES);
  if (hash("worker-ed25519", pk) != trusted)
    throw Error("untrusted", "worker key does not match the operator's pin");
  auto signature = envelope.substr(pk.size(), crypto_sign_BYTES);
  auto message = envelope.substr(offset);
  if (crypto_sign_verify_detached(raw(signature), raw(message), message.size(), raw(pk)) != 0)
    throw Error("attestation", "invalid cache signature");
  return decode(message);
}
} // namespace exchange

Digest CacheExchange::createWorker(const Path &key) {
  using namespace exchange;
  initialize();
  Seed seed;
  std::copy(KeyMagic.begin(), KeyMagic.end(), seed.data.begin());
  randombytes_buf(seed.bytes(), crypto_sign_SEEDBYTES);
  File file(open(key.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600));
  file.writeAll(seed.view());
  return Signer(key).worker();
}

} // namespace graphc
