#pragma once
#include "graphc/Cache/Exchange.h"

namespace graphc::exchange {
// Administrative API only, independent of graph queries. A trusted caller
// constructs the payload after checking the relevant local prerequisites.
enum class Role { Release, Proposal, Ready, Decision };
std::string_view format(Role);
using Path = CacheExchange::Path;
Digest signerID(const Path &key);
Digest attest(const Path &directory, Role, const Value &payload, const Path &key,
              Digest expectedSigner);
Value openAttestation(const Path &directory, Role, Digest id, Digest expectedSigner);
} // namespace graphc::exchange
