#pragma once
#include "Symbolic.h"

namespace graphc::detail::symbolic {
inline Value transcript(const Signature &sig, const ExternalTrace &trace,
                        const z3::model &model) {
  Array calls;
  for (auto &event : trace) {
    if (!model.eval(event.active, true).is_true())
      continue;
    auto &endpoint = sig.capabilities.at(event.operation);
    Array args;
    for (size_t i = 0; i < event.arguments.size(); ++i)
      args.push_back(slots::concrete(model, event.arguments[i], endpoint.parameters[i]));
    calls.emplace_back(
        Object{{"case", 0},
               {"name", event.operation},
               {"args", std::move(args)},
               {"result", slots::concrete(model, event.result, endpoint.result)}});
  }
  return Object{{"format", "graphc.replay/1"},
                {"capabilities", capabilityTable(sig.capabilities)},
                {"calls", std::move(calls)}};
}
} // namespace graphc::detail::symbolic
