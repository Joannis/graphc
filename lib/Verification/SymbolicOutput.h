#pragma once

#include "Slots.h"
#include "graphc/Runtime/Output.h"
#include <z3++.h>

namespace graphc::detail {
// On each live path, the output is a concatenation of single bytes and
// abstract callee slices. Each slice starts at its own byte zero. An untaken
// branch contributes an empty interval even when its expressions are expanded.
struct SymbolicOutput {
  using Term = z3::expr;
  struct Segment {
    Term begin, end, bytes;
    Term at(const Term &index) const {
      return bytes.is_array() ? z3::select(bytes, index - begin) : bytes;
    }
  };

  Term length;
  std::vector<Segment> segments;

  explicit SymbolicOutput(z3::context &z) : length(z.bv_val(0, 64)) {}
  SymbolicOutput(z3::context &z, const std::string &suffix)
      : length(slots::boundedWord<MaxOutputBytes>(z, ("size_" + suffix).c_str())) {
    auto region =
        z.constant(("bytes_" + suffix).c_str(), z.array_sort(z.bv_sort(64), z.bv_sort(8)));
    segments.push_back({z.bv_val(0, 64), length, region});
  }

  Term maximum() const {
    return length.ctx().bv_val(static_cast<unsigned>(MaxOutputBytes), 64);
  }

  void append(const Term &live, const Term &count, const Term &bytes) {
    if (segments.size() >= MaxExpressionOperations)
      throw Error("unsupported", "expanded output exceeds 4096 segments");
    auto end = z3::ite(live, length + count, length);
    segments.push_back({length, end, bytes});
    length = end;
  }

  Term at(const Term &index, size_t &budget) const {
    if (budget < segments.size())
      throw Error("unsupported", "expanded output lookup exceeds the formula budget");
    budget -= segments.size();
    Term byte = length.ctx().bv_val(0, 8);
    for (const auto &part : segments) {
      auto includes = z3::ule(part.begin, index) && z3::ult(index, part.end);
      byte = z3::ite(includes, part.at(index), byte);
    }
    return z3::zext(byte, 56);
  }

  void describe(Object &witness, const z3::model &model) const {
    auto size = model.eval(length, true).get_numeral_uint64();
    witness["output_length"] = size;
    // Keep diagnostic materialization bounded independently of model size.
    if (size > 4096 || segments.size() > 1024) {
      witness["output_omitted"] = true;
      return;
    }
    std::string data;
    for (const auto &part : segments) {
      auto end = model.eval(part.end, true).get_numeral_uint64();
      if (end > size || end < data.size())
        throw Error("solver", "inconsistent output model");
      while (data.size() < end) {
        auto index = length.ctx().bv_val(static_cast<unsigned>(data.size()), 64);
        data.push_back(
            static_cast<char>(model.eval(part.at(index), true).get_numeral_uint64()));
      }
    }
    if (data.size() != size)
      throw Error("solver", "incomplete output model");
    witness["output"] = Output(std::move(data)).value();
  }
};
} // namespace graphc::detail
