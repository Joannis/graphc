#pragma once

#include "Slots.h"
#include "graphc/Runtime/Output.h"
#include <memory>
#include <optional>
#include <span>
#include <z3++.h>

namespace graphc::detail {
// A bulk append transfers an arbitrary number of elements. Describe the
// written interval once, then resolve only indices actually read. The
// original array and the writes are immutable snapshots. Later overlapping
// writes take precedence. An inactive write has an empty interval.
struct SymbolicSpan {
  using Term = z3::expr;
  Term begin, end, source, bias;
  static Term read(const Term &data, const Term &index,
                   std::span<const SymbolicSpan> writes) {
    auto value = z3::select(data, index);
    for (const auto &write : writes) {
      auto includes = z3::ule(write.begin, index) && z3::ult(index, write.end);
      auto item = write.source.is_array() ? z3::select(write.source, index + write.bias)
                                          : write.source;
      value = z3::ite(includes, item, value);
    }
    return value;
  }
};

// On each live path, the output is a concatenation of single bytes and
// callee slices and borrowed byte spans. A span may start inside an array. An untaken
// branch contributes an empty interval even when its expressions are expanded.
struct SymbolicOutput {
  using Term = z3::expr;
  struct Segment {
    Term begin, end, bytes;
    std::optional<Term> offset = {};
    std::vector<SymbolicSpan> writes{};
    std::shared_ptr<const std::string> text{};
    Term at(const Term &index, size_t &budget) const {
      if (text) {
        // Literal spans are immutable. Length-only proofs and concrete
        // positions never need an SMT array proportional to the template.
        auto relative = (index - begin).simplify();
        auto &z = index.ctx();
        auto byte = [&](size_t i) {
          return z.bv_val(i < text->size() ? static_cast<unsigned char>((*text)[i]) : 0, 8);
        };
        if (relative.is_numeral())
          return byte(relative.get_numeral_uint64());
        if (text->size() > budget / 2)
          throw Error("unsupported", "symbolic text lookup exceeds the formula budget");
        budget -= text->size() * 2;
        // The enclosing segment test excludes indices outside this span.
        auto lookup = [&](auto &self, size_t first, size_t last) -> Term {
          if (last - first <= 1)
            return byte(first);
          auto mid = first + (last - first) / 2;
          auto left = self(self, first, mid);
          auto right = self(self, mid, last);
          return z3::ite(z3::ult(relative, z.bv_val(uint64_t(mid), 64)), left, right);
        };
        return lookup(lookup, 0, text->size());
      }
      if (!bytes.is_array())
        return bytes;
      auto relative = index - begin;
      return SymbolicSpan::read(bytes, offset ? *offset + relative : relative, writes);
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

  void append(const Term &live, const Term &count, const Term &bytes,
              std::optional<Term> offset = {}, std::span<const SymbolicSpan> writes = {}) {
    if (segments.size() >= MaxExpressionOperations)
      throw Error("unsupported", "expanded output exceeds 4096 segments");
    auto end = z3::ite(live, length + count, length);
    segments.push_back(
        {length, end, bytes, std::move(offset), {writes.begin(), writes.end()}});
    length = end;
  }

  Term at(const Term &index, size_t &budget) const {
    if (budget < segments.size())
      throw Error("unsupported", "expanded output lookup exceeds the formula budget");
    budget -= segments.size();
    Term byte = length.ctx().bv_val(0, 8);
    for (const auto &part : segments) {
      if (budget < part.writes.size())
        throw Error("unsupported", "expanded bulk output exceeds the formula budget");
      budget -= part.writes.size();
      auto includes = z3::ule(part.begin, index) && z3::ult(index, part.end);
      byte = z3::ite(includes, part.at(index, budget), byte);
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
    size_t remaining = 65536;
    for (const auto &part : segments) {
      auto end = model.eval(part.end, true).get_numeral_uint64();
      if (end > size || end < data.size())
        throw Error("solver", "inconsistent output model");
      if (part.text) {
        if (end > data.size()) {
          if (end - data.size() != part.text->size())
            throw Error("solver", "inconsistent static text interval");
          data += *part.text;
        }
        continue;
      }
      size_t cost = (end - data.size()) * part.writes.size();
      if (cost > remaining) {
        witness["output_omitted"] = true;
        return;
      }
      remaining -= cost;
      while (data.size() < end) {
        auto index = length.ctx().bv_val(static_cast<unsigned>(data.size()), 64);
        data.push_back(static_cast<char>(
            model.eval(part.at(index, remaining), true).get_numeral_uint64()));
      }
    }
    if (data.size() != size)
      throw Error("solver", "incomplete output model");
    witness["output"] = Output(std::move(data)).value();
  }
};
} // namespace graphc::detail
