#include "CallEffects.h"
#include "../Semantics/Sites.h"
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
uint64_t constant(const Term &arg) {
  uint64_t n = 0;
  if (!arg.is_bv() || arg.get_sort().bv_size() != 64 || !arg.simplify().is_numeral_u64(n))
    throw Error("unsupported", "dynamic or malformed external metadata");
  return n;
}
} // namespace

CallEffects::CallEffects(z3::context &z, const Signature &sig, const ExternalTrace &trace,
                         const std::map<NodeID, Function> &implementation)
    : z(z), count(z.bv_val(0, 64)), observed(count), mismatch(z.bool_val(false)),
      malformed(z.bool_val(false)), signature(sig) {
  if (sig.capabilities.empty())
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
          found->second != fn.sig.capabilities.at(expr.capability) || found->second.buffers)
        throw Error("unsupported", "incompatible external declaration in call graph");
      auto &endpoint = found->second;
      auto key = capabilityKey(expr.capability, endpoint);
      sites.emplace(std::array<uint64_t, 3>{word(id, 0), word(id, 1), site},
                    Endpoint{expr.capability,
                             endpoint.inputWidth(),
                             endpoint.result.width(),
                             {word(key, 0), word(key, 1), word(key, 2), word(key, 3)}});
    });
  }
  for (auto &event : trace) {
    auto &endpoint = sig.capabilities.at(event.operation);
    Expected e{event.operation, event.active, count, {}, {}};
    for (size_t j = 0; j < event.arguments.size(); ++j)
      append(e.args, event.arguments[j], endpoint.parameters.at(j));
    append(e.result, event.result, endpoint.result);
    expected.push_back(std::move(e));
    count = count + z3::ite(event.active, z.bv_val(1, 64), z.bv_val(0, 64));
  }
}

const CallEffects::Endpoint &CallEffects::resolve(const Terms &metadata) const {
  if (metadata.size() != 5)
    throw Error("unsupported", "incorrect external ABI");
  auto it = sites.find({constant(metadata[0]), constant(metadata[1]), constant(metadata[2])});
  if (it == sites.end())
    throw Error("unsupported", "external call does not name a checked origin and site");
  auto &ep = it->second;
  if (ep.inputs != constant(metadata[3]) || ep.outputs != constant(metadata[4]) ||
      ep.inputs > MaxSlots || ep.outputs > MaxSlots || !ep.outputs)
    throw Error("unsupported", "external call width differs from the checked endpoint");
  return ep;
}

Terms CallEffects::exchange(Term &path, const Endpoint &ep, const Terms &frame) {
  if (frame.size() != 4 + ep.inputs || frame.size() > GC_FRAME_WORDS ||
      failures.size() >= 1024)
    throw Error("unsupported", "invalid or excessive external call frames");
  auto valid = z.bool_val(true);
  for (unsigned j = 0; j < 4; ++j)
    valid = valid && frame[j] == z.bv_val(ep.key[j], 64);
  malformed = malformed || (path && !valid);
  path = path && valid;
  auto agrees = z.bool_val(false);
  Terms reply(ep.outputs, z.bv_val(0, 64));
  for (auto &event : expected) {
    if (ep.name != event.operation)
      continue;
    auto cost = 1 + ep.inputs + ep.outputs;
    if (cost > remaining)
      throw Error("unsupported", "external trace comparison budget exceeded");
    remaining -= cost;
    auto same = event.active && event.position == observed;
    for (size_t i = 0; i < ep.inputs; ++i)
      same = same && frame[4 + i] == event.args[i];
    for (size_t i = 0; i < ep.outputs; ++i)
      reply[i] = z3::ite(same, event.result[i], reply[i]);
    agrees = agrees || same;
  }
  auto different = path && !agrees;
  failures.push_back({ep.name, different, Terms(frame.begin() + 4, frame.end())});
  mismatch = mismatch || different;
  // After the first divergent request there is no justified reply. Retire
  // this path, preserving its prefix as a counterexample to the translation.
  path = path && agrees;
  observed = observed + z3::ite(path, z.bv_val(1, 64), z.bv_val(0, 64));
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
