#pragma once
#include "graphc/Verification/Verification.h"

namespace graphc {
// These scripts express proof obligations. Generating them does not establish
// a property and cannot create reusable verification evidence.
struct SMTObligation {
  NodeID contract, subject;
  Digest revision, implementation, statement;
  std::vector<NodeID> assumptions;
  std::string logic, domain, violation;
  // An entry theorem over an empty arena cannot be imported as a lemma
  // about a call with existing reservations.
  bool freshArena = false;
  // Logical projections preserve the depth of their same-subject premises.
  bool projection = false;
  // A self-recursive subject can contribute several execution frames.
  Value induction{};
  Object summary() const;
};

// Use an engine configured by registerVerification. A proof node selects its
// contract. A single formula may rely on still-unchecked callee statements.
SMTObligation smtObligation(Engine &, NodeID id);

// A complete, acyclic, depth-checked plan ordered assumptions first. Omitting
// the root selects every contract and proof request in the snapshot.
struct SMTPlan {
  std::vector<SMTObligation> obligations;
  int64_t depthBound = 0;
};
SMTPlan smtPlan(Engine &, std::optional<NodeID> root = {});
} // namespace graphc
