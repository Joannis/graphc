#include "Library.h"
#include <algorithm>
#include <set>

namespace graphc::api::stdlib {
namespace {
// A deterministic retrieval hint. A score never participates in the
// eligibility decision, and no token becomes a contract predicate.
using Words = std::set<std::string, std::less<>>;
Words words(std::string_view text) {
  Words result;
  std::string word;
  auto finish = [&] {
    if (word == "sort" || word == "ordered" || word == "sorting" || word == "ascending" ||
        word == "sorted" || word == "order")
      word = "order";
    if (word == "list" || word == "array" || word == "collection" || word == "vector")
      word = "collection";
    if (word == "add" || word == "addition" || word == "sum")
      word = "sum";
    if (word == "reading" || word == "read")
      word = "read";
    if (word.size() >= 2 && word != "the" && word != "into" && word != "of" && word != "to" &&
        word != "an")
      result.insert(word);
    word.clear();
  };
  for (unsigned char c : text) {
    if ('A' <= c && c <= 'Z')
      word += char(c - 'A' + 'a');
    else if (('a' <= c && c <= 'z') || ('0' <= c && c <= '9'))
      word += char(c);
    else
      finish();
  }
  finish();
  return result;
}
int similarity(const Entry &e, const Words &query) {
  if (query.empty())
    return 0;
  auto terms = e.key() + " " + e.capability->payload.at("description").string();
  for (auto &term : e.capability->payload.at("terms").array())
    terms += " " + term.string();
  auto tokens = words(terms);
  return std::ranges::count_if(query, [&](auto &w) { return tokens.contains(w); });
}

} // namespace

Match Catalog::evaluate(const Entry &entry, const Value &request) {
  auto target = targetFor(options.target, request);
  if (!target) {
    Match m{&entry};
    m.reject("unsupported_target", request.at("target"));
    return m;
  }
  library::Matcher matcher{onTarget(*target), *target,
                           options.grants ? &*options.grants : nullptr,
                           options.runner.memoryBytes};
  return matcher.evaluate(entry, request);
}

std::vector<Match> Catalog::find(const Value &request, bool declarationsOnly) {
  auto query = words(text(request, "text"));
  std::vector<Match> matches;
  for (auto *e : lookup(request)) {
    engine.invocation().check();
    auto similarityScore = similarity(*e, query);
    if (request.find("text") && similarityScore == 0)
      continue;
    Match candidate = declarationsOnly ? Match{e} : evaluate(*e, request);
    if (declarationsOnly)
      candidate.status =
          !e->direct ? "incompatible"
          : (e->specification->payload.at("requires") != true || !e->sig.capabilities.empty())
              ? "conditional"
              : "unknown";
    candidate.score += similarityScore * 10;
    matches.emplace_back(std::move(candidate));
  }
  std::ranges::sort(matches, [](const Match &a, const Match &b) {
    if (a.accepted() != b.accepted())
      return a.accepted();
    if (a.typeMatches != b.typeMatches)
      return a.typeMatches;
    if (a.score != b.score)
      return a.score > b.score;
    if (bool(a.entry->instance) != bool(b.entry->instance))
      return !a.entry->instance;
    if (a.reasons.size() != b.reasons.size())
      return a.reasons.size() < b.reasons.size();
    return a.entry->implementation->id < b.entry->implementation->id;
  });
  return matches;
}
} // namespace graphc::api::stdlib
