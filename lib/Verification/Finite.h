#pragma once
#include "ClosedProgram.h"

namespace graphc::detail::finite {
// Explicit limits bound model construction. Crossing one is never evidence
// that no additional transitions exist.
constexpr size_t MaxStates = 8192, MaxTransitions = 65536, MaxEvents = 256;
constexpr size_t MaxBytes = 16 * 1024 * 1024;
void fields(const Value &, std::initializer_list<std::string_view> allowed);
size_t bound(const Value &, std::string_view key, size_t fallback, size_t maximum);
Value normalize(const Type &, const Value &);
Array enumerate(const Type &, size_t maximum);
struct Alphabet {
  Array events;
  bool exhaustive;
};
Alphabet alphabet(const Type &, const Value *events);
Expr predicate(const Value &, const Signature &, bool result, std::string_view field);
std::string guard(const Error &error);

struct Budget {
  size_t remaining = 16 * 1024 * 1024;
  Value eval(const Expr &, const Array &, const Value &result = {});
  bool holds(const Expr &, const Array &, const Value &result = {});
};
bool stepSignature(const Signature &);
void registerTransitions(Engine &);
struct Machine {
  NodeID id;
  Program code;
  Machine(Context &, NodeID);
  const Signature &signature() const { return code.functions.at(id).sig; }
  Digest digest() const { return code.closures.at(id).digest; }
  Value run(Budget &, const Array &) const;
};
} // namespace graphc::detail::finite
