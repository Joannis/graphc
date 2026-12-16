#pragma once
#include "graphc/Graph/Identity.h"
#include "graphc/Graph/Value.h"
#include <llvm/Support/BLAKE3.h>

namespace graphc::detail {
class Hasher {
  llvm::BLAKE3 hasher;

public:
  explicit Hasher(std::string_view domain) {
    if (domain.empty() || domain.size() > 255)
      throw Error("identity", "invalid digest domain");
    update("GraphC\x01");
    uint8_t length = static_cast<uint8_t>(domain.size());
    hasher.update(llvm::ArrayRef<uint8_t>(&length, 1));
    update(domain);
  }
  void update(std::string_view bytes) { hasher.update(llvm::StringRef(bytes)); }
  Digest finish() { return {hasher.final()}; }
};
} // namespace graphc::detail
