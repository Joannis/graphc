#include "Composition.h"
#include <algorithm>

namespace graphc::api::stdlib {
namespace {
struct State {
  library::Flow flow;
  Path path;
};

// Equality provides a useful search skeleton. An op is only a request for
// a theorem over new formal arguments. Never copy it into the program body.
// Repeated subterms become references to a single evaluated call.
struct Skeleton {
  Array steps;
  std::map<std::string, size_t> previous;
  size_t depth;

  std::optional<Value> lower(const Value &term) {
    if (std::holds_alternative<bool>(term.data))
      return Array{"literal", "bool", term};
    if (std::holds_alternative<int64_t>(term.data))
      return Array{"literal", "i64", term};
    auto *items = std::get_if<Array>(&term.data);
    if (!items || items->empty())
      return {};
    auto &op = items->front();
    if (op == "arg" || op == "literal")
      return term;
    if (items->size() != 3 ||
        (op != "add" && op != "sub" && op != "mul" && op != "div" && op != "rem" &&
         op != "lt" && op != "gt" && op != "ge" && op != "le" && op != "eq" && op != "ne" &&
         op != "and" && op != "or" && op != "bit_and" && op != "bit_or" && op != "bit_xor"))
      return {};
    auto identity = encode(term);
    if (auto it = previous.find(identity); it != previous.end())
      return Array{"step", it->second};
    auto left = lower((*items)[1]);
    if (!left)
      return {};
    auto right = lower((*items)[2]);
    if (!right || steps.size() >= depth)
      return {};
    previous.emplace(std::move(identity), steps.size());
    steps.emplace_back(
        Object{{"args", Array{*left, *right}},
               {"ensures",
                Array{"eq", Array{"result"}, Array{op, Array{"arg", 0}, Array{"arg", 1}}}}});
    return Array{"step", steps.size() - 1};
  }
};

bool candidateFailure(const Error &error) {
  return error.code == "composition" || error.code == "type" || error.code == "ownership" ||
         error.code == "borrow" || error.code == "moved" || error.code == "lifetime" ||
         error.code == "arity" || error.code == "unchecked_result" ||
         error.code == "unsupported" || error.code == "test";
}
} // namespace

std::optional<Array> inferDataflow(const Value &request) {
  auto *post = request.find("ensures");
  if (!post)
    return {};
  auto *items = std::get_if<Array>(&post->data);
  if (!items || items->size() != 3 || (*items)[0] != "eq" ||
      (*items)[1] != Value(Array{"result"}))
    return {};
  Skeleton skeleton{
      {}, {}, request.find("depth") ? request.at("depth").unsignedInteger() : 6};
  if (!skeleton.lower((*items)[2]) || skeleton.steps.empty())
    return {};
  return std::move(skeleton.steps);
}

Value planDataflow(Catalog &catalog, const Value &request, const Target &target) {
  auto &steps = request.at("steps").array();
  std::vector<State> paths{{library::Flow(request), {}}};
  if (auto *sites = request.find("required_effects"))
    for (auto &effect : sites->array())
      paths[0].path.missing.insert(effect.string());
  size_t expanded = 0, edges = 0, attempted = 0;
  bool truncated = false;
  auto search = [&]() {
    return Object{{"expanded", expanded},
                  {"edges", edges},
                  {"attempted", attempted},
                  {"truncated", truncated}};
  };
  for (size_t i = 0; i < steps.size(); ++i) {
    auto &step = steps[i];
    auto choices = catalog.lookup(step);
    std::map<NodeID, Match> evaluated;
    std::vector<State> next;
    Array excluded;
    auto exclude = [&](const Entry &e, Value reasons) {
      if (excluded.size() < 8)
        excluded.emplace_back(Object{{"implementation", e.implementation->id.str()},
                                     {"reasons", std::move(reasons)}});
    };
    for (const auto &prior : paths) {
      if (expanded == MaxPaths) {
        truncated = true;
        break;
      }
      ++expanded;
      for (auto *entry : choices) {
        if (edges == MaxEdges) {
          truncated = true;
          break;
        }
        ++edges;
        auto &e = *entry;
        auto bindings = prior.path.bindings;
        if (!request.find("recovery") && i == prior.flow.resultStep &&
            !unify(request.at("output"), e.sig.result.value(), bindings))
          continue;
        try {
          if (!prior.flow.accepts(step, e.sig))
            continue;
        } catch (const Error &error) {
          if (error.code != "composition")
            throw;
          exclude(e, diagnostic(error));
          continue;
        }
        auto it = evaluated.find(e.implementation->id);
        if (it == evaluated.end()) {
          auto criteria = library::stepRequirements(request, i, e);
          it = evaluated.emplace(e.implementation->id, catalog.evaluate(e, criteria)).first;
          if (!it->second.accepted())
            exclude(e, it->second.reasons);
        }
        const auto &m = it->second;
        if (!m.accepted())
          continue;
        bool consistent = true;
        for (auto &[key, type] : m.substitutions)
          if (bindings.try_emplace(key, type).first->second != type)
            consistent = false;
        if (!consistent)
          continue;
        auto candidate = prior;
        try {
          candidate.flow.append(step, e.subject, e.sig);
        } catch (const Error &error) {
          if (error.code != "composition")
            throw;
          exclude(e, diagnostic(error));
          continue;
        }
        auto &path = candidate.path;
        path.bindings = std::move(bindings);
        path.calls.emplace_back(m);
        path.score += m.score;
        for (auto &site : m.sites)
          path.missing.erase(site.string());
        if (next.size() == MaxPaths) {
          truncated = true;
          break;
        }
        next.emplace_back(std::move(candidate));
      }
      if (edges == MaxEdges || next.size() == MaxPaths)
        break;
    }
    if (next.empty())
      return blocked(
          truncated ? "search_limit" : "no_compatible_step",
          Object{{"step", i}, {"excluded", std::move(excluded)}, {"search", search()}});
    std::stable_sort(next.begin(), next.end(), [](const auto &a, const auto &b) {
      if (a.path.missing.size() != b.path.missing.size())
        return a.path.missing.size() < b.path.missing.size();
      return a.path.score > b.path.score;
    });
    paths = std::move(next);
  }
  std::optional<Object> rejected;
  for (auto &state : paths) {
    if (attempted == MaxPlans) {
      truncated = true;
      break;
    }
    auto &path = state.path;
    if (!path.missing.empty()) {
      if (!rejected)
        rejected =
            blocked("missing_operation", Array(path.missing.begin(), path.missing.end()));
      continue;
    }
    ++attempted;
    path.links = std::move(state.flow.links);
    Object proposal;
    try {
      proposal = materialize(catalog, request, target, path);
    } catch (const Error &error) {
      if (!candidateFailure(error))
        throw;
      proposal = blocked("unverified_candidate", diagnostic(error));
    }
    if (proposal.at("status") == "compatible") {
      proposal["search"] = search();
      return proposal;
    }
    if (!rejected)
      rejected = std::move(proposal);
  }
  if (truncated)
    return blocked("search_limit", Object{{"search", search()},
                                          {"first_failure", rejected->at("obligations")}});
  rejected->emplace("search", search());
  return *rejected;
}
} // namespace graphc::api::stdlib
