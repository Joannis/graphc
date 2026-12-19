#pragma once
#include "ExternalTrace.h"
#include <array>
#include <map>

namespace graphc::detail::symbolic {
// Synchronize calls by their observable order, never by expression site.
// Site and capability identity still have to pass the real broker checks.
class CallEffects {
public:
  struct Endpoint {
    std::string name;
    size_t inputs, outputs;
    std::array<uint64_t, 4> key;
  };
  CallEffects(z3::context &, const Signature &, const ExternalTrace &,
              const std::map<NodeID, Function> &implementation);
  const Endpoint &resolve(const Terms &metadata) const;
  Terms exchange(Term &path, const Endpoint &, const Terms &frame);
  Term invalid() const { return malformed; }
  Term difference() const { return mismatch || observed != count; }
  void describe(Object &, const z3::model &) const;

private:
  struct Expected {
    std::string operation;
    Term active, position;
    Terms args, result;
  };
  struct Divergence {
    std::string operation;
    Term active;
    Terms args;
  };
  z3::context &z;
  Term count, observed, mismatch, malformed;
  const Signature &signature;
  std::map<std::array<uint64_t, 3>, Endpoint> sites;
  std::vector<Expected> expected;
  std::vector<Divergence> failures;
  size_t remaining = 128 * 1024;
};
} // namespace graphc::detail::symbolic
