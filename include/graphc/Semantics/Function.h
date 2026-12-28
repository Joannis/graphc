#pragma once

#include "graphc/Graph/Expressions.h"
#include "graphc/Query/Query.h"
#include "graphc/Semantics/Type.h"
#include <optional>

namespace graphc {

inline constexpr int SemanticsVersion = 21;
inline constexpr size_t MaxParameters = 8;
inline constexpr size_t MaxCapabilities = 32;
inline constexpr size_t MaxExternalBytes = 64 * 1024;
inline constexpr int64_t MaxCallDepth = 256;
inline constexpr size_t MaxExpressionSlots = 32768;
inline constexpr int64_t MaxIterations = 16 * 1024 * 1024;
inline constexpr int64_t MaxProofIterations = 64;

inline constexpr size_t MaxInputBytes = 16 * 1024 * 1024;
inline constexpr size_t MaxOutputBytes = 16 * 1024 * 1024;
inline constexpr size_t MaxStaticTextBytes = 1024 * 1024;
inline constexpr size_t MaxMemoryBytes = 128 * 1024 * 1024;
inline constexpr size_t DefaultMemoryBytes = 32 * 1024 * 1024;

struct Effects {
  bool input = false;
  bool output = false;
  bool memory = false;
  static Effects parse(const Value &);
  Value value() const;
  bool operator==(const Effects &) const = default;
};

// References are transparent to type equality. Format 2 describes a
// composite containing at least one other shared type.
struct TypeDefinition {
  static constexpr std::string_view Format = "graphc.type/1";
  static constexpr std::string_view Composite = "graphc.type/2";
  static bool reserved(const Value &payload);
  static bool accepts(const Node &);
  static Type parse(const Value &payload, const Type::Resolver &resolve = {});
  static Type read(SemanticRead, const Type::Resolver &resolve = {});
};
Node makeType(NodeID id, const Type &type, Value metadata = Object{});
// Derive direct layout edges before resolving forward references in a snapshot.
Node typeNode(NodeID id, Value payload, Value metadata = Object{});
Value typeRef(NodeID id);
Type readLayout(const Snapshot &, NodeID id);

// A named immutable literal resolved in the selected graph snapshot.
struct Constant {
  static constexpr std::string_view Format = "graphc.constant/1";
  static constexpr std::string_view Linked = "graphc.constant/2";
  Type type;
  Value value;
  static bool reserved(const Value &payload);
  static bool accepts(const Node &);
  static Constant parse(const Value &payload, const Type::Resolver &resolve = {});
  static Constant read(SemanticRead, const Type::Resolver &resolve = {});
  Value payload() const;
};
Node makeConstant(NodeID id, const Type &type, Value value, Value metadata = Object{});
// Forward references require a final read against the fully assembled snapshot.
Node constantNode(NodeID id, Value payload, Value metadata = Object{});
Constant readConstant(const Snapshot &, NodeID id);

struct CallInterface {
  std::vector<Type> parameters;
  Type result;
  // Only for external operations. Zero marks an inline parameter or result.
  struct Buffers {
    std::vector<size_t> inputs;
    size_t output;
    bool operator==(const Buffers &) const = default;
  };
  std::optional<Buffers> buffers{};
  Value value() const;
  static CallInterface parse(const Value &, const Type::Resolver &resolve = {});
  static CallInterface external(const Value &, const Type::Resolver &resolve = {});
  uint64_t bufferLayout() const;
  unsigned outputKind() const;
  void validate(const Array &arguments) const;
  size_t inputWidth() const;
  bool hasCollections() const;
  std::vector<int64_t> flatten(const Array &arguments) const;
  bool operator==(const CallInterface &) const = default;
};

using Capabilities = std::map<std::string, CallInterface, std::less<>>;
bool validCapability(std::string_view name);
Digest capabilityKey(std::string_view name, const CallInterface &);
Object capabilityTable(const Capabilities &);

struct Signature : CallInterface {
  Effects effects{};
  Capabilities capabilities{};
  // Tagged status records and fallible booleans. A Result is intrinsically
  // fallible. This field is part of the checked public interface.
  std::string failure{};
  Signature() = default;
  Signature(std::vector<Type> parameters, Type result, Effects effects = {},
            Capabilities capabilities = {})
      : CallInterface{std::move(parameters), std::move(result)}, effects(effects),
        capabilities(std::move(capabilities)) {}
  // value() describes the graph's "interface" field. description() includes all effects.
  Object description() const;
  static Signature fromPayload(const Value &, const Type::Resolver &resolve = {});
  static Signature parse(const Value &, const Type::Resolver &resolve = {});
  bool framed() const;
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
  AShr,
  Literal,
  Array,
  Record,
  At,
  Put,
  Length,
  Field,
  With,
  Ok,
  Error,
  IsOk,
  Unwrap,
  UnwrapError,
  InputLength,
  Byte,
  Emit,
  EmitText,
  OutputLength,
  OutputByte,
  Constant,
  ProofIndex,
  Vector,
  String,
  Capacity,
  Append,
  Concat,
  Slice,
  Cast,
  External,
  Variant,
  CaseIndex,
  IsCase,
  CaseField,
  NodeCount,
  Allocate,
  TryAllocate,
  Move,
  Drop,
  Borrow,
  Mut,
  InputView,
  Range,
  Each,
  Push,
  TryPush,
  Extend,
  TryExtend,
  Reserve,
  TryReserve,
  Insert,
  TryInsert,
  Remove,
  Contains,
  Get,
  GetOr,
  Sort,
  SortBy,
  Clear,
  EmitBytes,
  PutField,
  Utf8,
  MemoryLimit,
  MemoryUsed,
  MemoryPeak,
  TextLiteral,
  BytesLiteral,
  Base64Encode,
  Base64Decode,
  Base64DecodeInto
};
std::string_view name(Op);

struct Expr {
  Op op;
  Type type;
  int64_t number = 0;
  NodeID target{};
  std::vector<Expr> inputs{};
  std::string capability{};
  // Shared by symbolic output segments and any copies of this typed tree.
  std::shared_ptr<const std::string> text{};
  bool staticText() const {
    return op == Op::EmitText || op == Op::TextLiteral || op == Op::BytesLiteral;
  }
  bool writesOutput() const {
    return op == Op::Emit || op == Op::EmitText || op == Op::EmitBytes;
  }
  bool literal() const { return op == Op::Literal || op == Op::Constant; }
  bool hasTarget() const { return op == Op::Call || op == Op::Constant; }
  bool memoryOperation() const {
    return op >= Op::Allocate || (op == Op::Record && type.boxed()) ||
           ((op == Op::Field || op == Op::At || op == Op::Put || op == Op::Slice ||
             op == Op::Length || op == Op::Capacity) &&
            inputs.at(0).type.indirect());
  }
  Value pack() const;
  static Expr unpack(const Value &);
};

struct Function {
  NodeID id;
  Signature sig;
  Expr body;
  std::map<NodeID, Signature> callees;
  bool taskGroup = false;
  std::string serialize() const;
  static Function deserialize(std::string_view);
};

Node makeFunction(NodeID id, const Signature &signature, Value body,
                  Value metadata = Object{});
Node functionNode(NodeID id, Value payload, Value metadata = Object{});
Expr checkPredicate(const Value &predicate, const Signature &sig, bool allowResult,
                    std::string_view field = "predicate");
// Formal guarantees can mention an arbitrary proof index. Ordinary predicates
// (including sampled properties) and preconditions have no such binding.
Expr checkPostcondition(const Value &predicate, const Signature &sig);
Signature readSignature(Context &ctx, NodeID id, bool asCallee = false);
Signature readSignature(const Snapshot &snapshot, NodeID id, bool asCallee = false);
void registerSemantics(Engine &engine);

} // namespace graphc
