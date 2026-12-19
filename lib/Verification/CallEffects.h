#pragma once
#include "ByteEffects.h"
#include "ExternalTrace.h"
#include "RuntimeReference.h"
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
    std::optional<std::array<uint64_t, 4>> key;
    size_t words() const { return inputs + (key ? 4 : 0); }
  };
  CallEffects(z3::context &, const Signature &, const ExternalTrace &,
              const std::map<NodeID, Function> &implementation, const RuntimeReference &);
  LoopValidation *const loop;
  const Term &position() const { return observed; }
  const Endpoint &resolve(const Terms &metadata) const;
  const Endpoint &memory(const Terms &metadata) const;
  static uint64_t constant(const Term &arg);
  Term transfer(Term &path, const Term &kind, std::string_view bytes, const Term &initial);
  static Term status(const Term &owner);
  Terms exchange(Term &path, const Endpoint &, const Terms &frame,
                 std::optional<ByteEffects> &output);
  Term invalid() const { return malformed; }
  Term difference() const { return mismatch || observed != count; }
  void describe(Object &, const z3::model &) const;

private:
  struct Expected {
    std::string operation;
    Term active, position;
    Terms args, result;
    std::optional<Term> emitted;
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
  std::map<std::array<uint64_t, 4>, Endpoint> commands;
  std::vector<Expected> expected;
  std::vector<Divergence> failures;
  size_t remaining = 128 * 1024;
};
} // namespace graphc::detail::symbolic
