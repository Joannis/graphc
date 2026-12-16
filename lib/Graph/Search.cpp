#include "Search.h"
#include "Pages.h"

namespace graphc {
namespace detail {
Search::Search(std::string_view text, SearchOptions options) : options(options), text(text) {
  if (options.mode == SearchMode::Name)
    return;
  // Compute an inclusive binary range once. Canonical lowercase hex with
  // fixed dash positions has the same order as the underlying UUID bytes.
  high.bytes.fill(0xff);
  auto first = low.str(), last = high.str();
  if (text.size() <= first.size()) {
    prefix = true;
    for (size_t i = 0; i < text.size(); ++i) {
      char c = text[i];
      if (first[i] == '-' ? c != '-' : !((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) {
        prefix = false;
        break;
      }
      first[i] = last[i] = c;
    }
    if (prefix) {
      low = NodeID::parse(first);
      high = NodeID::parse(last);
    }
  }
  if (!prefix && options.mode == SearchMode::ID)
    throw Error("identity", "invalid UUID prefix");
}

void Search::consider(NodeID id, const std::string *name) {
  bool match = prefix && (text.empty() || (low <= id && id <= high));
  if (!match && name)
    match = options.mode == SearchMode::Name ? *name == text
                                             : name->find(text) != std::string::npos;
  if (match && page.total++ >= options.offset && page.ids.size() < options.limit)
    page.ids.push_back(id);
}
} // namespace detail

SearchPage Snapshot::search(std::string_view text, SearchOptions options) const {
  detail::Search search(text, options);
  if (pages) {
    pages->search(search);
  } else {
    for (const auto &[id, node] : nodes()) {
      if (!search.accepts(node->kind))
        continue;
      const auto *label = search.names() ? node->metadata.find("name") : nullptr;
      search.consider(id, label ? std::get_if<std::string>(&label->data) : nullptr);
    }
  }
  return std::move(search.page);
}
} // namespace graphc
