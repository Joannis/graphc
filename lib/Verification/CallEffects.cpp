#include "CallEffects.h"
#include "../Semantics/Sites.h"
#include "graphc/Lowering/GuardCodes.h"
#include "graphc/Semantics/Storage.h"
#include <bit>

namespace graphc::detail::symbolic {
namespace {
uint64_t word(const auto &identity, unsigned n) {
  uint64_t value = 0;
  for (unsigned i = 0; i < 8; ++i)
    value = (value << 8) | identity.bytes[8 * n + i];
  return value;
}
void append(Terms &args, const Term &value, const Type &type) {
  auto packed = slots::pack(value);
  for (unsigned j = 0; j < type.width(); ++j)
    args.push_back(slots::slice(packed, j, 1));
}
} // namespace
uint64_t CallEffects::constant(const Term &arg) {
  uint64_t n = 0;
  if (!arg.is_bv() || arg.get_sort().bv_size() != 64 || !arg.simplify().is_numeral_u64(n))
    throw Error("unsupported", "dynamic or malformed external metadata");
  return n;
}

CallEffects::CallEffects(z3::context &z, const Signature &sig, const ExternalTrace &trace,
                         const std::map<NodeID, Function> &implementation,
                         const RuntimeReference &runtime)
    : loop(runtime.loop), z(z), count(z.bv_val(0, 16)), observed(count),
      mismatch(z.bool_val(false)), malformed(z.bool_val(false)), signature(sig) {
  if (sig.capabilities.empty() && !sig.effects.memory)
    return;
  for (auto &[id, fn] : implementation) {
    size_t site = 0;
    eachExpression(fn.body, [&](const Expr &expr) {
      ++site;
      if (expr.op != Op::External)
        return;
      if (sites.size() >= 4096)
        throw Error("unsupported", "more than 4096 external sites");
      auto found = sig.capabilities.find(expr.capability);
      if (found == sig.capabilities.end() ||
          found->second != fn.sig.capabilities.at(expr.capability))
        throw Error("unsupported", "incompatible external declaration in call graph");
      auto &endpoint = found->second;
      auto key = capabilityKey(expr.capability, endpoint);
      sites.emplace(
          std::array<uint64_t, 3>{word(id, 0), word(id, 1), site},
          Endpoint{expr.capability, endpoint.inputWidth(), endpoint.result.width(),
                   std::array{word(key, 0), word(key, 1), word(key, 2), word(key, 3)}});
    });
  }
  for (auto &event : trace) {
    Expected e{event.operation, event.active, count, {}, {}, {}};
    if (event.operation.starts_with("@")) {
      e.args = event.arguments;
      auto result = slots::pack(event.result);
      auto width = result.get_sort().bv_size() / 64;
      for (unsigned j = 0; j < width; ++j)
        e.result.push_back(slots::slice(result, j, 1));
      if (auto it = runtime.dispatches.find(expected.size());
          it != runtime.dispatches.end()) {
        auto &[origin, site, code, emitted] = it->second;
        e.emitted = emitted;
        std::array key{code, word(origin, 0), word(origin, 1), site};
        Endpoint ep{event.operation, e.args.size() - bool(emitted), width, {}};
        auto [stored, fresh] = commands.emplace(key, ep);
        if (!fresh && (stored->second.inputs != ep.inputs || stored->second.outputs != width))
          throw Error("unsupported", "conflicting storage command widths");
      }
    } else {
      auto &endpoint = sig.capabilities.at(event.operation);
      for (size_t j = 0; j < event.arguments.size(); ++j)
        append(e.args, event.arguments[j], endpoint.parameters.at(j));
      append(e.result, event.result, endpoint.result);
    }
    expected.push_back(std::move(e));
    count = count + z3::ite(event.active, z.bv_val(1, 16), z.bv_val(0, 16));
  }
}

const CallEffects::Endpoint &CallEffects::resolve(const Terms &metadata) const {
  if (metadata.size() != 5 && metadata.size() != 7)
    throw Error("unsupported", "incorrect external ABI");
  auto it = sites.find({constant(metadata[0]), constant(metadata[1]), constant(metadata[2])});
  if (it == sites.end())
    throw Error("unsupported", "external call does not name a checked origin and site");
  auto &ep = it->second;
  auto &interface = signature.capabilities.at(ep.name);
  if (bool(interface.buffers) != (metadata.size() == 7) ||
      (interface.buffers && (constant(metadata[5]) != interface.bufferLayout() ||
                             constant(metadata[6]) != interface.outputKind())))
    throw Error("unsupported", "buffered call layout differs from the checked endpoint");
  if (ep.inputs != constant(metadata[3]) || ep.outputs != constant(metadata[4]) ||
      ep.inputs > MaxSlots || ep.outputs > MaxSlots || !ep.outputs)
    throw Error("unsupported", "external call width differs from the checked endpoint");
  return ep;
}

const CallEffects::Endpoint &CallEffects::memory(const Terms &metadata) const {
  if (metadata.size() != 4)
    throw Error("unsupported", "incorrect memory ABI");
  auto it = commands.find({constant(metadata[0]), constant(metadata[1]),
                           constant(metadata[2]), constant(metadata[3])});
  if (it == commands.end())
    throw Error("unsupported",
                "memory command differs from checked origin, site or operation");
  return it->second;
}

Term CallEffects::status(const Term &owner) {
  return z3::ite(owner == 0, owner.ctx().bv_val(guardCode("allocation"), 32),
                 owner.ctx().bv_val(0, 32));
}

Term CallEffects::transfer(Term &path, const Term &kind, std::string_view bytes,
                           const Term &initial) {
  Endpoint ep{RuntimeReference::literal(constant(kind), bytes), 1, 1, {}};
  std::optional<ByteEffects> none;
  return exchange(path, ep, {initial}, none).front();
}

Terms CallEffects::exchange(Term &path, const Endpoint &ep, const Terms &frame,
                            std::optional<ByteEffects> &output) {
  if (frame.size() != ep.words() || frame.size() > GC_FRAME_WORDS || failures.size() >= 1024)
    throw Error("unsupported", "invalid or excessive external call frames");
  auto valid = z.bool_val(true);
  auto header = ep.words() - ep.inputs;
  for (unsigned j = 0; j < header; ++j)
    valid = valid && frame[j] == z.bv_val(ep.key->at(j), 64);
  malformed = malformed || (path && !valid);
  path = path && valid;
  auto agrees = z.bool_val(false);
  Terms reply(ep.outputs, z.bv_val(0, 64));
  bool emits = false, first = true;
  for (auto &event : expected) {
    if (ep.name != event.operation)
      continue;
    auto cost = 1 + ep.inputs + ep.outputs;
    if (cost > remaining)
      throw Error("unsupported", "external trace comparison budget exceeded");
    remaining -= cost;
    auto same = event.active && event.position == observed;
    for (size_t i = 0; i < ep.inputs; ++i)
      same = same && frame[header + i] == event.args[i];
    if (event.emitted) {
      if (!output)
        throw Error("unsupported", "storage output without a sink");
      emits = true;
      auto &out = *output;
      same = same && out.initialized && out.length == event.args.back();
      auto offset = out.index - out.length;
      auto hit = path && same && z3::uge(out.index, out.length) &&
                 z3::ult(offset, event.result.front());
      out.value = z3::ite(hit, z3::select(*event.emitted, offset), out.value);
      out.written = out.written || hit;
    }
    for (size_t i = 0; i < ep.outputs; ++i)
      // Only a path with a matching event can consume the answer.
      reply[i] = first ? event.result[i] : z3::ite(same, event.result[i], reply[i]);
    first = false;
    agrees = agrees || same;
  }
  auto different = path && !agrees;
  failures.push_back({ep.name, different, Terms(frame.begin() + header, frame.end())});
  mismatch = mismatch || different;
  // After the first divergent request there is no justified reply. Retire
  // this path, preserving its prefix as a counterexample to the translation.
  path = path && agrees;
  if (emits)
    output->setLength(path, output->length + reply.front());
  observed = observed + z3::ite(path, z.bv_val(1, 16), z.bv_val(0, 16));
  return reply;
}

void CallEffects::describe(Object &out, const z3::model &model) const {
  out["call_index"] = model.eval(observed, true).get_numeral_uint64();
  for (auto &call : failures) {
    if (!model.eval(call.active, true).is_true())
      continue;
    auto &endpoint = signature.capabilities.at(call.operation);
    Array words;
    for (auto &arg : call.args)
      words.emplace_back(std::bit_cast<int64_t>(model.eval(arg, true).get_numeral_uint64()));
    out["lowered_call"] = Object{{"name", call.operation},
                                 {"words", std::move(words)},
                                 {"result_slots", endpoint.result.width()}};
    return;
  }
  out["lowered_call"] = Value{};
}
} // namespace graphc::detail::symbolic
