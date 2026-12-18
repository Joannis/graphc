#pragma once

#include "graphc/Verification/Library.h"

namespace graphc::library {

struct Entry {
  const Node *implementation, *capability, *specification, *applicability, *evidence;
  NodeID subject;
  Signature sig;
  std::string package;
  bool direct;
  const Value *instance = nullptr;
  static Entry read(const Snapshot &, const Node &implementation);
  bool refersTo(NodeID id) const;
  std::string key() const { return capability->payload.at("key").string(); }
  Object summary() const;
  QueryResult profile(Engine &) const;
  std::optional<NodeID> contract(const Snapshot &) const;
};

struct Match {
  const Entry *entry;
  std::string status = "compatible";
  Array reasons{};
  Object substitutions{}, resources{}, checks{}, machine{};
  Array effects{}, sites{};
  Value bounds{};
  int64_t score = 0;
  bool typeMatches = true;
  bool accepted() const { return status == "compatible"; }
  bool requiresFreshArena() const;
  void reject(std::string code, Value detail = {}, std::string state = "incompatible");
  Object value(bool verbose = false) const;
};

// Eligibility and replay use the same checker. A replay validates a pinned
// choice independently of the current inventory, ranking or launch grants.
// Only the launcher can authorize a live provider call.
struct Matcher {
  Engine &engine;
  const Target &target;
  const CapabilityGrants *grants = nullptr;
  uint64_t memoryBytes = MaxMemoryBytes;
  bool replay = false;
  Match evaluate(const Entry &, const Value &request) const;
};

std::optional<Target> targetFor(const Target &selected, const Value &request);
Value substituteResult(const Value &predicate, const Value &replacement);
std::optional<Value> propertyPredicate(const Signature &, std::string_view property);
bool proofRequested(const Value &);
std::optional<Value> postcondition(const Signature &, const Value &);
Object evaluateClaim(Engine &, const Entry &, const Value &request);
bool unify(const Value &pattern, const Value &type, Object &substitutions);
Value normalize(const Value &request, std::string_view op);
std::string architecture(const Target &target);
std::string method(const Node &obligation);

} // namespace graphc::library
