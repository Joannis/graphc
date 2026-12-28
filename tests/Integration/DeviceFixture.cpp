#include "../../tools/graph-device/Device.h"
#include <cstdio>

namespace graphc::device {
Result execute(const Batch &batch, Cleanup &) {
  std::puts("Synthetic SDK diagnostic");
  if (batch.inputs.size() != 2 || batch.outputWidth != 1 ||
      batch.inputs[0].size() != batch.rows || batch.inputs[1].size() != batch.rows)
    throw Error("fixture", "unexpected test batch");
  Result result{"Synthetic test device", {}};
  for (size_t i = 0; i < batch.rows; ++i) {
    auto a = batch.inputs[0][i], b = batch.inputs[1][i];
    result.words.push_back(a == 99 ? 0 : a * b);
  }
  return result;
}
} // namespace graphc::device
