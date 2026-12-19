#pragma once
#include "graphc/Cache/Exchange.h"

namespace graphc::exchange {
// Administrative API only, independent of graph queries. A trusted caller
// constructs the payload after checking the relevant local prerequisites.
enum class Role { Release, Proposal, Ready, Decision };
std::string_view format(Role);
using Path = CacheExchange::Path;
Digest signerID(const Path &key);
// Determine a record identity privately before committing the winning
// decision to the coordinator journal. Only publish after that commit.
Digest attestationID(Role, const Value &payload, const Path &key, Digest expectedSigner);
void copyAttestation(const Path &from, const Path &to, Role, Digest id);
Digest attest(const Path &directory, Role, const Value &payload, const Path &key,
              Digest expectedSigner);
Value openAttestation(const Path &directory, Role, Digest id, Digest expectedSigner);
} // namespace graphc::exchange
