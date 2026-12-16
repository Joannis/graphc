#pragma once

#include "graphc/Query/Query.h"

namespace graphc {

inline constexpr int SemanticsVersion = 2;
inline constexpr size_t MaxParameters = 8;
inline constexpr int64_t MaxCallDepth = 256;
inline constexpr size_t MaxExpressionDepth = 48;
inline constexpr size_t MaxExpressionOperations = 4096;
inline constexpr int64_t MaxIterations = 16 * 1024 * 1024;
inline constexpr int64_t MaxProofIterations = 64;

enum class Type { I64, Bool };
std::string_view name(Type);
Type type(std::string_view);
Type scalarType(const Value &);

struct Signature {
  std::vector<Type> parameters;
  Type result;
  Value value() const;
  static Signature parse(const Value &);
  void validate(const Array &arguments) const;
  bool operator==(const Signature &) const = default;
};

enum class Op {
  Integer,
  Boolean,
  Argument,
  Result,
  Add,
  Sub,
  Mul,
  Div,
  Rem,
  Eq,
  Ne,
  Lt,
  Le,
  Gt,
  Ge,
  And,
  Or,
  Not,
  If,
  Call,
  Assert,
  Let,
  Local,
  Fold,
  BitAnd,
  BitOr,
  BitXor,
  Shl,
  LShr,
  AShr
};
std::string_view name(Op);

struct Expr {
  Op op;
  Type type;
  int64_t number = 0;
  NodeID target{};
  std::vector<Expr> inputs{};
  Value pack() const;
  static Expr unpack(const Value &);
};

struct Function {
  NodeID id;
  Signature sig;
  Expr body;
  std::map<NodeID, Signature> callees;
  std::string serialize() const;
  static Function deserialize(std::string_view);
};

Node makeFunction(NodeID id, const Signature &signature, Value body,
                  Value metadata = Object{});
Node functionNode(NodeID id, Value payload, Value metadata = Object{});
Expr checkPredicate(const Value &predicate, const Signature &sig, bool allowResult);
Signature readSignature(Context &ctx, NodeID id);
void registerSemantics(Engine &engine);

} // namespace graphc
