#pragma once

#include "../Library/Matching.h"
#include "Internal.h"
#include "graphc/Packages/Package.h"
#include "graphc/Verification/Library.h"

namespace graphc::api::stdlib {
using library::Entry;
using library::Match;
using library::method;
using library::normalize;
using library::postcondition;
using library::proofRequested;
using library::targetFor;
using library::unify;

// Keep exactly one immutable, package-validated view per session. A draft
// has no committed binding identity and is always indexed from its fork.
struct Index {
  explicit Index(Snapshot snapshot);
  Snapshot view;
  std::optional<packages::Installation> installation;
  std::vector<Entry> entries;
  std::map<std::string, std::vector<size_t>, std::less<>> byKey;
  std::map<NodeID, std::vector<size_t>> byID;
  std::map<NodeID, std::vector<const Node *>> retained;
  // Direct public declarations only, mapped to the representative implementation.
  std::map<NodeID, size_t> families;
  std::vector<size_t> visible;
  std::map<std::string, std::vector<size_t>, std::less<>> unary;
  std::vector<size_t> continuations(const Type &source) const;
};

struct Catalog {
  Store &store;
  const SessionOptions &options;
  Engine engine;
  std::map<std::string, std::unique_ptr<Engine>> cross;
  std::shared_ptr<const Index> index;
  Transaction *draft;

  Catalog(Store &, const SessionOptions &, Snapshot, Transaction *,
          std::shared_ptr<const Index> *previous = nullptr, InvocationControl control = {});
  Engine &onTarget(const Target &target);
  std::vector<Match> find(const Value &request, bool declarationsOnly = false);
  Match evaluate(const Entry &, const Value &request);
  std::vector<const Entry *> lookup(const Value &request) const;
  Value evidence(const Entry &, const Value &request, bool verbose);
  Value coverage(const Value &request, const Value &args);
  Value challenges(const Entry &, const Value &request);
  Value inspect(std::string_view op, const Value &args, const Value &request);
  Value compose(std::string_view op, const Value &request);
  Value plan(const Value &request);
  Value missing(const Value &request, const Value &args);
  Value propose(const Value &request);
  Value generics(const Value &request, const Value &args);
  Value generalize(const Value &request);
  Value dispatch(std::string_view op, const Value &args, const Value &request);
  Value specialize(std::string_view op, const Value &args, const Value &request);
  Value run(std::string_view op, const Value &args);
};

Value creation(const Node &node);
Value compare(Catalog &, const Value &request);
} // namespace graphc::api::stdlib
