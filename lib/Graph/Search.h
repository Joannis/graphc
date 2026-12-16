#pragma once
#include "graphc/Graph/Graph.h"

namespace graphc::detail {
// Shared matching and pagination rules for dense and paged snapshots.
// The search borrows text only for the synchronous scan.
class Search {
public:
  Search(std::string_view text, SearchOptions options);
  bool names() const {
    return options.mode == SearchMode::Name ||
           (options.mode == SearchMode::Text && !text.empty());
  }
  bool accepts(NodeKind kind) const { return !options.kind || kind == *options.kind; }
  bool inRange(NodeID first, NodeID last) const {
    return names() || (low <= last && high >= first);
  }
  void consider(NodeID id, const std::string *name);

  SearchOptions options;
  SearchPage page;

private:
  std::string_view text;
  bool prefix = false;
  NodeID low{}, high{};
};
} // namespace graphc::detail
