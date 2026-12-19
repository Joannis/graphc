#include "graphc/Cache/Attestation.h"
#include "Internal.h"

namespace graphc::exchange {
namespace {
constexpr std::string_view Protocol = "graphc/deployment/ed25519";
constexpr int64_t Version = 1;
} // namespace
std::string_view format(Role role) {
  switch (role) {
  case Role::Release:
    return "graphc.release/1";
  case Role::Proposal:
    return "graphc.proposal/1";
  case Role::Ready:
    return "graphc.ready/1";
  case Role::Decision:
    return "graphc.decision/1";
  }
  throw Error("attestation", "unknown role");
}
Digest signerID(const Path &key) { return Signer(key).worker(); }

namespace {
std::string seal(Role role, const Value &payload, const Path &key, Digest expected) {
  Signer signer(key);
  if (signer.worker() != expected)
    throw Error("untrusted", "signing identity differs from operator pin");
  auto kind = format(role);
  auto message = encode(Array{Protocol, Version, kind, expected.hex(), payload});
  return signer.sign(message);
}
} // namespace
Digest attestationID(Role role, const Value &payload, const Path &key, Digest expected) {
  return hash(format(role), seal(role, payload, key, expected));
}
void copyAttestation(const Path &from, const Path &to, Role role, Digest id) {
  auto kind = format(role);
  auto bytes = Directory(from).read(kind, id);
  if (Directory(to).put(kind, bytes) != id)
    throw Error("attestation", "changed deployment record");
}
Digest attest(const Path &directory, Role role, const Value &payload, const Path &key,
              Digest expected) {
  return Directory(directory).put(format(role), seal(role, payload, key, expected));
}
Value openAttestation(const Path &directory, Role role, Digest id, Digest expected) {
  auto kind = format(role);
  auto document = authenticate(Directory(directory).read(kind, id), expected);
  auto &fields = document.array();
  if (fields.size() != 5 || fields[0] != Protocol || fields[1] != Version ||
      fields[2] != kind || fields[3] != expected.hex())
    throw Error("attestation", "wrong signed deployment record");
  fields[4].object();
  return fields[4];
}
} // namespace graphc::exchange
