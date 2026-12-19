#include "TaskValidation.h"
#include <set>

namespace graphc::detail {
namespace {
void require(bool ok, std::string_view what) {
  if (!ok)
    throw Error("unsupported", "task translation: " + std::string(what));
}

bool readsCurrent(const Expr &expr) { return expr.op == Op::Local && expr.number == 0; }

// Derive each input slice from de Bruijn indices and the checked types.
// Channel zero names the public input frame. Channel n+1 is job n's
// complete return frame, including an optional Result discriminant.
Array wiring(const Function &fn, const Expr &call, const std::vector<bool> &cancels) {
  Array result;
  for (auto &expr : call.inputs) {
    size_t channel = 0, offset = 0;
    if (expr.op == Op::Argument) {
      auto index = size_t(expr.number);
      require(index < fn.sig.parameters.size(), "argument outside the entry frame");
      for (size_t j = 0; j < index; ++j)
        offset += fn.sig.parameters[j].width();
    } else {
      bool payload = expr.op == Op::Unwrap;
      auto &local = payload ? expr.inputs.front() : expr;
      require(local.op == Op::Local && size_t(local.number) < cancels.size(),
              "channel must refer to an earlier producer");
      channel = cancels.size() - local.number;
      require(payload == cancels[channel - 1], "incorrect channel payload");
      offset = size_t(payload);
    }
    result.emplace_back(Array{channel, offset, expr.type.width()});
  }
  return result;
}
} // namespace

void validateTaskSchedule(const Function &fn, const Value &declaration,
                          const Value &schedule) {
  require(fn.taskGroup && declaration.at("workers") == schedule.at("workers") &&
              declaration.at("deadline_ms") == schedule.at("deadline_ms"),
          "host limits differ from the checked declaration");
  auto &steps = schedule.at("steps").array();
  require(steps.size() >= 2 && steps.size() <= MaxChannels + 1,
          "invalid number of scheduled tasks");
  auto *current = &fn.body;
  std::vector<bool> cancels;
  std::set<NodeID> targets;
  size_t bytes = 0;
  for (auto &step : steps) {
    bool join = cancels.size() == steps.size() - 1;
    require(join || current->op == Op::Let, "missing producer binding");
    auto &call = join ? *current : current->inputs[0];
    require(call.op == Op::Call && call.target.str() == step.at("target") &&
                call.type.width() == step.at("width").unsignedInteger(),
            "scheduled job differs from the checked call");
    targets.insert(call.target);
    require(wiring(fn, call, cancels) == step.at("args").array(), "argument wiring mismatch");
    size_t error = 0;
    if (!join) {
      current = &current->inputs[1];
      bytes += 8 * call.type.width();
      if (current->op == Op::If) {
        auto &test = current->inputs[0];
        auto &failure = current->inputs[2];
        require(call.type.kind() == Type::Kind::Result && test.op == Op::IsOk &&
                    readsCurrent(test.inputs.front()) && failure.op == Op::Error &&
                    failure.inputs.front().op == Op::UnwrapError &&
                    readsCurrent(failure.inputs.front().inputs.front()) &&
                    failure.type == fn.sig.result,
                "incorrect cancellation or propagated error");
        error = call.type.part(1).width();
        current = &current->inputs[1];
      }
      cancels.push_back(error > 0);
    }
    require(error == step.at("error_width").unsignedInteger(), "incorrect error width");
  }
  require(bytes == schedule.at("channel_bytes").unsignedInteger() &&
              (!declaration.find("channel_bytes") ||
               bytes <= declaration.at("channel_bytes").unsignedInteger()),
          "channel reservation mismatch");
  require(targets.size() == fn.callees.size(), "missing scheduled targets");
}
} // namespace graphc::detail
