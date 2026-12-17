#pragma once
#include "../../lib/Runtime/Memory.h"
#include "graphc/Semantics/Function.h"

namespace graphc::worker {
// Decode the entire plan before the filter is installed. Afterwards import
// uses only the validated offsets, the fixed arena and the argument frame.
class Transfers {
  struct Parameter {
    uint64_t slot, format;
    bool borrow, view;
  };
  struct Span {
    size_t offset, length;
  };
  std::vector<Parameter> params;
  std::vector<Span> spans;

public:
  bool active = false;
  size_t budget = 0, bytes = 0;
  uint64_t result = 0;

  Transfers(const Value &plan, const Array &cases, size_t in, size_t out) {
    if (plan.isNull())
      return;
    active = true;
    static_assert(GC_DEFAULT_BYTES == DefaultMemoryBytes && GC_MAX_BYTES == MaxMemoryBytes);
    static_assert(GC_MAX_IO_BYTES == MaxInputBytes && GC_MAX_IO_BYTES == MaxOutputBytes);
    budget = plan.at("budget").unsignedInteger();
    if (budget > MaxMemoryBytes || in > MaxSlots || !out || out > MaxSlots ||
        plan.object().size() != 4 || plan.at("params").array().size() > MaxParameters ||
        plan.at("lengths").array().size() != cases.size())
      throw Error("protocol", "invalid worker memory request");
    for (const auto &row : cases)
      if (row.array().size() != in)
        throw Error("protocol", "incorrect argument frame width");
    if (!plan.at("result").isNull()) {
      result = plan.at("result").unsignedInteger();
      if (out != 1 || !gc_valid_format(result))
        throw Error("protocol", "invalid result descriptor");
    }
    uint64_t end = 0;
    for (const auto &p : plan.at("params").array()) {
      uint64_t slot = p.at("slot").unsignedInteger(),
               format = p.at("format").unsignedInteger();
      const auto &mode = p.at("mode").string();
      bool view = mode == "view";
      if (p.object().size() != 3 || (!view && mode != "move" && mode != "mut") ||
          slot < end || slot >= in || !gc_valid_format(format))
        throw Error("protocol", "invalid argument descriptor");
      end = slot + (view ? 3 : 1);
      if (end > in)
        throw Error("protocol", "descriptor outside the argument frame");
      for (const auto &row : cases)
        for (size_t i = slot; i < end; ++i)
          if (row.array()[i].integer())
            throw Error("protocol", "nonzero descriptor placeholder");
      params.push_back({slot, format, mode != "move", view});
    }
    for (const auto &row : plan.at("lengths").array()) {
      if (row.array().size() != params.size())
        throw Error("protocol", "incorrect argument transfer count");
      for (size_t i = 0; i < params.size(); ++i) {
        uint64_t length = row.array()[i].unsignedInteger();
        if (length > MaxCollectionBytes - bytes ||
            (gc_nested(params[i].format) ? length < 16
                                         : length % gc_stride(params[i].format) != 0))
          throw Error("protocol", "invalid argument transfer length");
        spans.push_back({bytes, length});
        bytes += length;
      }
    }
  }

  bool streamState() const noexcept {
    return active && !result && params.size() == 1 && params.front().slot == 0 &&
           params.front().borrow && !params.front().view;
  }

  int import(GCMemory &m, size_t row, const uint8_t *data, int64_t *frame) const noexcept {
    for (size_t i = 0; i < params.size(); ++i) {
      auto [offset, length] = spans[row * params.size() + i];
      const auto &p = params[i];
      uint64_t ticket;
      if (int code = graphc_import(&m, p.format, data + offset, length, &ticket))
        return code;
      frame[p.slot] = static_cast<int64_t>(ticket);
      if (p.view) {
        frame[p.slot + 1] = 0;
        uint64_t descriptor[GC_FRAME_WORDS] = {p.format, ticket, 0, UINT64_MAX};
        if (int code = graphc_dispatch(&m, GC_LENGTH, descriptor))
          return code;
        frame[p.slot + 2] = static_cast<int64_t>(descriptor[0]);
      }
    }
    return 0;
  }

  int finish(GCMemory &m, const int64_t *frame) const noexcept {
    for (size_t i = params.size(); i; --i) {
      const auto &p = params[i - 1];
      if (p.borrow && graphc_release(&m, frame[p.slot]))
        return GC_INVALID_OWNER;
    }
    // All unreturned graph owners must have been dropped by generated code.
    return graphc_used(&m) ? GC_INVALID_OWNER : 0;
  }
};
} // namespace graphc::worker
