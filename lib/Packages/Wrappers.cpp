#include "Wrappers.h"
#include "graphc/Packages/Native.h"
#include <algorithm>
#include <array>

namespace graphc::packages::internal {
namespace {
void require(bool ok, const std::string &message) {
  if (!ok)
    throw Error("native_contract", message);
}

void explanation(const Value &v) {
  auto &text = v.string();
  require(text.size() <= 512 && text.find_first_not_of(" \t\r\n") != std::string::npos &&
              text.find('\0') == std::string::npos,
          "expected a nonblank native failure or totality explanation");
}

void calls(const Value &v) {
  auto letter = [](char c) {
    return c == '_' || ('a' <= c && c <= 'z') || ('A' <= c && c <= 'Z');
  };
  require(v.array().size() <= 256, "too many C functions on one native wrapper");
  std::string_view previous;
  for (auto &item : v.array()) {
    auto &s = item.string();
    require(!s.empty() && s.size() <= 127 && letter(s.front()) &&
                std::ranges::all_of(
                    s, [&](char c) { return letter(c) || ('0' <= c && c <= '9'); }),
            "expected a C function name");
    require(previous < s, "native calls must be sorted and unique");
    previous = s;
  }
}
} // namespace

void checkWrappers(const Object &operations) {
  bool checked = std::ranges::any_of(
      operations, [](const auto &op) { return op.second.find("wrapper") != nullptr; });
  if (!checked)
    return; // Unannotated historical releases carry no checked claim.
  for (const auto &[name, value] : operations) {
    auto *w = value.find("wrapper");
    require(w && w->at("format") == "graphc.wrapper/1" &&
                validCapability(w->at("function").string()) && w->at("inline") == true,
            "expected an inline graphc.wrapper/1 on every operation including " + name);
    calls(w->at("calls"));
    auto &outcome = w->at("outcome");
    auto &ownership = value.at("ownership");
    auto mode = ownership == "value" ? "value" : ownership.at("mode").string();
    bool total = outcome == "infallible";
    require(w->object().size() == 5 + size_t(total), "invalid wrapper fields for " + name);
    require(mode == "create"    ? outcome == "handle"
            : mode == "release" ? outcome == "release"
                                : outcome == "result" || outcome == "status" || total,
            "wrapper outcome disagrees with ownership for " + name);
    if (total)
      explanation(w->at("reason"));
  }
}

void checkTransportWrappers(const Value &wrappers) {
  constexpr std::array fields = {"configure", "destroy",       "open_peer",
                                 "handshake", "receive",       "transmit",
                                 "pending",   "shutdown_peer", "close_peer"};
  auto &callbacks = wrappers.at("callbacks").object();
  require(wrappers.object().size() == 2 &&
              wrappers.at("format") == "graphc.transport-wrappers/1" &&
              callbacks.size() == fields.size(),
          "expected checked transport callback declarations");
  for (auto name : fields) {
    auto *item = wrappers.at("callbacks").find(name);
    require(item && item->object().size() == 2, std::string("missing callback ") + name);
    calls(item->at("calls"));
    explanation(item->at("failure"));
  }
}

void WrapperSites::check(const Node &node, const Signature &sig, const std::string &operation,
                         const Value &declaration) {
  auto *wrapper = declaration.find("wrapper");
  if (!wrapper) {
    if (node.payload.find("inline"))
      throw Error("native_contract", "missing checked wrapper for " + operation,
                  node.id.str());
    return;
  }
  auto &outcome = wrapper->at("outcome");
  auto *name = node.metadata.find("name"), *inlined = node.payload.find("inline");
  if (!name || *name != wrapper->at("function") || !inlined || *inlined != true ||
      functions.try_emplace(operation, node.id).first->second != node.id)
    throw Error("native_wrapper",
                "raw operation outside its checked inline wrapper: " + operation,
                node.id.str());
  // An owner cannot be fabricated, and a failed release cannot be
  // converted to success. Both must expose the exact provider reply.
  if (outcome == "release" || outcome == "handle") {
    Array direct{"external", operation};
    for (size_t i = 0; i < sig.parameters.size(); ++i)
      direct.emplace_back(Array{"arg", i});
    if (node.payload.at("body") != Value(std::move(direct)))
      throw Error("native_wrapper",
                  "forward the handle or release result directly: " + operation,
                  node.id.str());
  }
  bool result = sig.result.kind() == Type::Kind::Result;
  bool matches = outcome == "result"    ? result
                 : outcome == "status"  ? sig.failure == "error" || sig.failure == "status"
                 : outcome == "handle"  ? sig.result == nativeHandle()
                 : outcome == "release" ? sig.failure == "false"
                                        : sig.failure.empty() && !result;
  if (!matches)
    throw Error("native_wrapper",
                "return type or failure annotation disagrees with " + operation,
                node.id.str());
}
} // namespace graphc::packages::internal
