#pragma once

#include "graphc/Runtime/Input.h"

namespace graphc {
// A reference pins both a logical constant and the exact bytes reviewed for
// this use. The content digest uses the input-bytes domain even when the
// fixture supplies the expected output of a test.
struct FixtureRef {
  NodeID id;
  Digest digest;
  bool operator==(const FixtureRef &) const = default;
  Value value() const;
  static std::optional<FixtureRef> parse(const Value &);
  static FixtureRef fromRoot(const Node &);
  std::string read(Engine &) const;
  std::string read(Context &) const;
};

inline constexpr size_t FixtureChunkBytes = 256 * 1024;
// Root first, then its ordered parts. Store all nodes in the same transaction.
// Different roots have independent logical IDs and can share chunk revisions.
std::vector<Node> makeFixture(NodeID id, const Input &input, Value metadata = Object{});
bool isFixture(const Node &);
std::vector<NodeID> fixtureParts(const Node &);
void registerFixtures(Engine &);
} // namespace graphc
