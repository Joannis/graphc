#include "graphc/Runtime/Fixture.h"
#include <algorithm>
#include <llvm/ADT/StringExtras.h>

namespace graphc {
namespace {
constexpr std::string_view Format = "graphc.fixture/1";
constexpr std::string_view PartFormat = "graphc.chunk/1";

std::vector<NodeID> parts(NodeID id, size_t size) {
  std::vector<NodeID> ids;
  for (size_t offset = 0; offset < size; offset += FixtureChunkBytes)
    ids.push_back(
        NodeID::named("graphc.fixture/1/" + id.str() + "/" + std::to_string(ids.size())));
  return ids;
}

std::vector<Dependency> edges(const std::vector<NodeID> &ids) {
  std::vector<Dependency> result;
  for (auto id : ids)
    result.push_back({id, DependencyKind::Resource});
  std::sort(result.begin(), result.end());
  return result;
}

const Value &resources(NodeID id, NodeKind kind, const Value &payload,
                       std::string_view format) {
  if (kind != NodeKind::Constant || payload.object().size() != 2 ||
      payload.at("format") != format)
    throw Error("fixture", "expected a byte fixture or chunk constant", id.str());
  return payload.at("resources");
}

struct Header {
  size_t size;
  Digest digest;
  std::vector<NodeID> ids;
};

Header header(NodeID id, NodeKind kind, const Value &payload,
              const std::vector<Dependency> &dependencies) {
  auto &value = resources(id, kind, payload, Format);
  auto size = value.at("bytes").integer();
  if (value.object().size() != 2 || size < 0 || static_cast<uint64_t>(size) > MaxInputBytes)
    throw Error("fixture", "invalid fixture descriptor", id.str());
  auto ids = parts(id, static_cast<size_t>(size));
  if (dependencies != edges(ids))
    throw Error("fixture", "inconsistent fixture dependencies", id.str());
  return {static_cast<size_t>(size), Digest::parse(value.at("digest").string()),
          std::move(ids)};
}

std::string materialize(Context &ctx, NodeID id, const Value &) {
  auto root = ctx.read(id);
  auto metadata = header(id, root.kind, root.payload, root.dependencies);
  std::string contents;
  contents.reserve(metadata.size);
  for (auto part : metadata.ids) {
    auto node = ctx.read(part);
    auto &data = resources(part, node.kind, node.payload, PartFormat);
    auto &hex = data.at("hex").string();
    auto count = std::min(FixtureChunkBytes, metadata.size - contents.size());
    if (!node.dependencies.empty() || data.object().size() != 1 || hex.size() != count * 2 ||
        !std::all_of(hex.begin(), hex.end(),
                     [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); }))
      throw Error("fixture", "invalid fixture chunk", part.str());
    auto input = Input::parse(data);
    contents.append(input.bytes());
  }
  if (hash("input-bytes", contents) != metadata.digest)
    throw Error("fixture_digest", "fixture chunks disagree with the declared digest",
                id.str());
  return contents;
}

std::string check(const FixtureRef &ref, std::string bytes) {
  if (bytes.size() > MaxInputBytes || hash("input-bytes", bytes) != ref.digest)
    throw Error("fixture_digest", "fixture differs from the pinned bytes", ref.id.str());
  return bytes;
}
} // namespace

Value FixtureRef::value() const {
  return Object{{"fixture", id.str()}, {"digest", digest.hex()}};
}

std::optional<FixtureRef> FixtureRef::parse(const Value &value) {
  if (!std::holds_alternative<Object>(value.data) || !value.find("fixture"))
    return {};
  if (value.object().size() != 2 || !value.find("digest"))
    throw Error("fixture", "expected fixture UUID and byte digest");
  return FixtureRef{NodeID::parse(value.at("fixture").string()),
                    Digest::parse(value.at("digest").string())};
}

FixtureRef FixtureRef::fromRoot(const Node &root) {
  return {root.id, header(root.id, root.kind, root.payload, root.dependencies).digest};
}

std::string FixtureRef::read(Engine &engine) const {
  return check(*this, engine.run("fixture", id).bytes);
}

std::string FixtureRef::read(Context &ctx) const {
  return check(*this, ctx.query("fixture", id));
}

std::vector<Node> makeFixture(NodeID id, const Input &input, Value metadata) {
  auto bytes = input.bytes();
  auto ids = parts(id, bytes.size());
  std::vector<Node> nodes;
  nodes.reserve(1 + ids.size());
  nodes.emplace_back(id, NodeKind::Constant,
                     Object{{"format", Format}, {"resources", input.identity()}}, edges(ids),
                     std::move(metadata));
  for (auto part : ids) {
    auto slice = bytes.substr(0, FixtureChunkBytes);
    Object data{{"hex", llvm::toHex(llvm::StringRef(slice), true)}};
    nodes.emplace_back(part, NodeKind::Constant,
                       Object{{"format", PartFormat}, {"resources", std::move(data)}});
    bytes.remove_prefix(slice.size());
  }
  return nodes;
}

bool isFixture(const Node &node) {
  auto *format = node.payload.find("format");
  return node.kind == NodeKind::Constant && format && *format == Format;
}

std::vector<NodeID> fixtureParts(const Node &node) {
  return header(node.id, node.kind, node.payload, node.dependencies).ids;
}

void registerFixtures(Engine &engine) {
  engine.define("fixture", GRAPHC_FIXTURE_VERSION,
                Object{{"format", Format}, {"chunk_bytes", FixtureChunkBytes}}, materialize);
}
} // namespace graphc
