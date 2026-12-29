#include "RuntimeReference.h"
#include "../Semantics/Sites.h"
#include "graphc/Semantics/Storage.h"
#include <llvm/Support/SaveAndRestore.h>

namespace graphc::detail::symbolic {
namespace {
// This table specifies the worker protocol from the checked operation.
// In particular, recoverable forms cannot be exchanged with trapping ones.
unsigned opcode(Op op) {
  switch (op) {
  case Op::Field:
    return GC_FIELD;
  case Op::PutField:
    return GC_PUT_FIELD;
  case Op::Drop:
    return GC_DROP;
  case Op::Borrow:
    return GC_BORROW;
  case Op::Slice:
    return GC_SLICE;
  case Op::Length:
    return GC_LENGTH;
  case Op::Capacity:
    return GC_CAPACITY;
  case Op::At:
    return GC_AT;
  case Op::Put:
    return GC_PUT;
  case Op::Push:
    return GC_PUSH;
  case Op::TryPush:
    return GC_TRY_PUSH;
  case Op::Extend:
    return GC_EXTEND;
  case Op::TryExtend:
    return GC_TRY_EXTEND;
  case Op::Reserve:
    return GC_RESERVE;
  case Op::TryReserve:
    return GC_TRY_RESERVE;
  case Op::Insert:
    return GC_INSERT;
  case Op::TryInsert:
    return GC_TRY_INSERT;
  case Op::Remove:
    return GC_REMOVE;
  case Op::Get:
    return GC_GET;
  case Op::GetOr:
    return GC_GET_OR;
  case Op::Contains:
    return GC_CONTAINS;
  case Op::Clear:
    return GC_CLEAR;
  case Op::Sort:
  case Op::SortBy:
    return GC_SORT;
  case Op::EmitBytes:
    return GC_EMIT;
  case Op::MemoryLimit:
    return GC_LIMIT;
  case Op::MemoryPeak:
    return GC_PEAK;
  case Op::Base64Encode:
    return GC_BASE64_ENCODE;
  case Op::Base64Decode:
    return GC_BASE64_DECODE;
  case Op::Base64DecodeInto:
    return GC_BASE64_DECODE_INTO;
  case Op::MemoryUsed:
    return GC_USED;
  default:
    throw Error("unsupported", "unmodeled storage command");
  }
}

void append(Terms &args, const Term &value, bool descriptor = false) {
  auto bits = slots::pack(value);
  auto width = bits.get_sort().bv_size() / 64;
  for (size_t i = 0; i < width; ++i)
    args.push_back(slots::slice(bits, i, 1));
  if (descriptor && width == 1) {
    args.push_back(bits.ctx().bv_val(0, 64));
    args.push_back(bits.ctx().bv_val(-1, 64));
  }
  if (descriptor && width != 1 && width != 3)
    throw Error("unsupported", "invalid storage descriptor width");
}
} // namespace

Term RuntimeReference::invoke(const Function &fn, const Terms &arguments, Term &live) {
  auto ownership = fn.sig.effects.memory ? checkOwnership(fn) : Cleanup{};
  LocalFrame activation{localBytes ? planLocalBytes(fn, ownership) : LocalBytePlan{}, {}};
  llvm::SaveAndRestore active(frame, &activation);
  auto *parent = function;
  auto *outer = plan;
  auto *previous = graph.runtime;
  graph.runtime = this;
  plan = &ownership;
  function = &fn;
  auto result = graph.eval(fn.body, arguments, nullptr, live);
  for (auto position : ownership.parameters)
    drop(nullptr, fn.sig.parameters.at(position), arguments.at(position), live);
  function = parent;
  plan = outer;
  graph.runtime = previous;
  return result;
}

void RuntimeReference::enterLocal(const Expr &binding) {
  if (auto it = frame->plan.capacities.find(&binding); it != frame->plan.capacities.end())
    frame->buffers.emplace(&binding, Buffer{word(0), Terms(it->second, word(0))});
}

void RuntimeReference::releaseLocal(const Expr &expr, const Type &type, const Term &owner,
                                    Term &live) {
  frame->buffers.erase(&expr);
  if (plan->locals.contains(&expr))
    drop(&expr, type, owner, live);
}

void RuntimeReference::drop(const Expr *origin, const Type &type, const Term &owner,
                            Term &live) {
  command(origin, GC_DROP, {word(type.storageFormat()), owner, word(0), word(UINT64_MAX)},
          Type::I64, live);
}

// Each successful request gets a fresh arbitrary answer. A synchronous
// failure ends both executions at the same matched prefix. We deliberately
// do not constrain tickets by a specific allocation history.
Term RuntimeReference::reply(const Type &type, const Term &live) {
  if (graph.trace->size() >= 256)
    throw Error("unsupported", "runtime trace exceeds 256 expanded operations");
  auto name = "runtime_reply_" + std::to_string(graph.trace->size());
  auto sort = type.collection() ? z.bv_sort(64 * type.width()) : valueSort(z, type);
  auto value = z.constant(name.c_str(), sort);
  if (!type.collection())
    graph.assumptions = graph.assumptions && z3::implies(live, slots::valid(value, type));
  return value;
}

Term RuntimeReference::command(const Expr *origin, unsigned code, Terms args,
                               const Type &type, Term &live) {
  auto index = graph.trace->size();
  auto result = reply(type, live);
  if (code == GC_DROP)
    result = word(0);
  uint64_t site = origin ? expressionSite(function->body, *origin) : 0;
  if ((origin && !site) || args.size() > GC_FRAME_WORDS)
    throw Error("unsupported", "invalid worker storage event");
  Dispatch event{function->id, site, code, {}};
  auto name = "@memory." + function->id.str() + "." + std::to_string(site) + "." +
              std::to_string(code);
  auto path = live;
  if (code == GC_EMIT) {
    // The cursor is implicit in the memory context. Transfer a shared
    // arbitrary byte span on successful return. A full sink may also trap.
    args.push_back(graph.outputLength());
    graph.assumptions =
        graph.assumptions &&
        z3::implies(path, z3::ule(result, graph.emitted.maximum() - graph.outputLength()));
    auto bytes = "runtime_bytes_" + std::to_string(index);
    event.emitted = z.constant(bytes.c_str(), z.array_sort(z.bv_sort(64), z.bv_sort(8)));
    graph.append(live, result, *event.emitted, *origin);
  }
  dispatches.emplace(index, std::move(event));
  graph.trace->push_back({std::move(name), path, std::move(args), result});
  return result;
}

std::string RuntimeReference::literal(uint64_t kind, std::string_view data) {
  return "@buffer." + std::to_string(kind) + "." + hash("blob", data).hex();
}

Term RuntimeReference::allocate(const Expr &expr, const Terms &args, Term &live,
                                bool recover) {
  if (expr.op == Op::TextLiteral || expr.op == Op::BytesLiteral) {
    auto owner = reply(expr.type, live);
    auto kind = expr.op == Op::TextLiteral ? GC_TEXT : GC_BYTES;
    graph.trace->push_back({literal(kind, *expr.text), live, {word(0)}, owner});
    ++literals;
    if (!recover)
      graph.require(live, owner != 0, "allocation", true, expr);
    return owner;
  }
  Terms words;
  unsigned code = 0;
  if (expr.op == Op::Utf8) {
    words.push_back(word(expr.inputs.front().type.storageFormat()));
    append(words, graph.eval(expr.inputs.front(), args, nullptr, live), true);
    code = recover ? GC_TRY_UTF8 : GC_UTF8;
  } else {
    words.push_back(word(expr.type.storageFormat()));
    if (expr.op == Op::Record) {
      words.push_back(word(expr.type.ownerMask()));
      code = recover ? GC_TRY_RECORD : GC_RECORD_INIT;
    } else if (expr.op == Op::Allocate)
      code = recover ? GC_TRY_ALLOC : GC_ALLOC;
    else
      throw Error("unsupported", "unknown allocation operation");
    for (auto &item : expr.inputs)
      append(words, graph.eval(item, args, nullptr, live));
  }
  return command(&expr, code, std::move(words), expr.type, live);
}

Term RuntimeReference::eval(const Expr &expr, const Terms &args, Term &live) {
  if (auto it = frame->plan.owners.find(&expr); it != frame->plan.owners.end())
    return accessLocal(expr, args, live, frame->buffers.at(it->second));
  auto child = [&](size_t i) { return graph.eval(expr.inputs.at(i), args, nullptr, live); };
  switch (expr.op) {
  case Op::InputView:
    return z3::concat(z3::concat(word(UINT64_MAX), word(0)), graph.input->length);
  case Op::Move:
    return child(0);
  case Op::Mut: {
    auto owner = child(0);
    graph.locals.push_back(slots::slice(owner, 0, 1));
    auto result = child(1);
    graph.locals.pop_back();
    return result;
  }
  case Op::Each:
    throw Error("unsupported", "runtime-sized collection iteration needs a loop summary");
  case Op::Allocate:
  case Op::Utf8:
  case Op::Record:
  case Op::BytesLiteral:
  case Op::TextLiteral:
    return allocate(expr, args, live, false);
  case Op::TryAllocate: {
    const auto &allocation = expr.inputs.front();
    auto owner = allocate(allocation, args, live, true);
    auto yes = live && owner != 0, no = live && owner == 0;
    graph.locals.push_back(owner);
    auto success = graph.eval(expr.inputs[1], args, nullptr, yes);
    graph.locals.pop_back();
    releaseLocal(expr, allocation.type, owner, yes);
    auto failure = graph.eval(expr.inputs[2], args, nullptr, no);
    live = yes || no;
    return z3::ite(owner != 0, success, failure);
  }
  case Op::MemoryPeak:
  case Op::MemoryUsed:
  case Op::MemoryLimit:
    return command(&expr, opcode(expr.op), {}, expr.type, live);
  default:
    break;
  }
  auto code = opcode(expr.op);
  auto &source = expr.inputs.front().type;
  auto &layout = source.storage();
  Terms words{word(source.storageFormat())};
  append(words, child(0), true);
  if (code == GC_BASE64_ENCODE)
    words.push_back(word(gc_kind(expr.type.storageFormat())));
  if (code == GC_BASE64_DECODE_INTO)
    words.push_back(word(expr.inputs[1].type.storageFormat()));
  if (code == GC_FIELD || code == GC_PUT_FIELD) {
    auto &field = layout.part(expr.number);
    words.push_back(word(layout.offset(expr.number)));
    words.push_back(word(field.owner() ? 0 : field.width()));
  }
  if (code == GC_SORT) {
    auto &row = layout.part(0);
    bool byField = expr.op == Op::SortBy;
    auto &key = byField ? row.part(expr.number) : row;
    auto direction = key.kind() == Kind::Text ? GC_LEXICAL
                     : key == Type::F32       ? GC_FLOAT32
                     : key == Type::F64       ? GC_FLOAT64
                     : key.isSigned()         ? GC_SIGNED
                                              : GC_UNSIGNED;
    words.push_back(word(byField ? row.offset(expr.number) : 0));
    words.push_back(word(direction | (row.boxed() ? GC_BOXED : 0)));
  }
  bool lookup =
      code == GC_GET || code == GC_GET_OR || code == GC_REMOVE || code == GC_CONTAINS;
  bool view = code == GC_EXTEND || code == GC_TRY_EXTEND || code == GC_BASE64_DECODE_INTO ||
              (lookup && layout.part(0).owner());
  for (size_t i = 1; i < expr.inputs.size(); ++i)
    append(words, child(i), i == 1 && view);
  return command(&expr, code, std::move(words), expr.type, live);
}

// For this closed class, the only observable arena actions are the original
// allocation and release. A direct operation can inspect only the local
// sequence, and the lexical push bound rules out growth of its reservation.
Term RuntimeReference::accessLocal(const Expr &expr, const Terms &args, Term &live,
                                   Buffer &buffer) {
  if (expr.op == Op::Capacity)
    return word(buffer.data.size());
  if (expr.op == Op::Length)
    return buffer.length;
  if (expr.op == Op::Clear) {
    buffer.length = z3::ite(live, word(0), buffer.length);
    return word(0);
  }
  bool push = expr.op == Op::Push;
  auto operand = [&](size_t i) { return graph.eval(expr.inputs[i], args, nullptr, live); };
  auto index = push ? word(0) : operand(1);
  auto value = expr.op == Op::At ? word(0) : operand(expr.inputs.size() - 1);
  auto count = buffer.length;
  if (push)
    index = count;
  else
    graph.require(live, z3::ult(index, count), "bounds", true, expr);
  if (expr.op == Op::At) {
    auto answer = word(0);
    for (size_t i = 0; i < buffer.data.size(); ++i)
      answer = z3::ite(index == word(i), buffer.data[i], answer);
    return answer;
  }
  graph.require(live, z3::ule(value, word(255)), "byte_range", true, expr);
  // The admissibility analysis guarantees this even when both branches and
  // nested operands append. The reservation cannot need to grow.
  for (size_t i = 0; i < buffer.data.size(); ++i)
    buffer.data[i] = z3::ite(live && index == word(i), value, buffer.data[i]);
  if (!push)
    return count;
  auto next = count + word(1);
  buffer.length = z3::ite(live, next, count);
  return next;
}
} // namespace graphc::detail::symbolic
