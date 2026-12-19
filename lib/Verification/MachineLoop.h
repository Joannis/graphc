#pragma once
#include "LoopValidation.h"
#include "Machine.h"

namespace graphc::detail::machine {
// Select a candidate cut point. Its correspondence to the source loop is
// an obligation, independent of how the point was found.
void locateLoop(symbolic::LoopValidation &, const Procedure &);

struct LoopFrame {
  Registers registers;
  std::map<int64_t, Word> stack;
  std::set<std::string> inputRegisters{"SP"}, arbitrary;
  std::set<int64_t> inputStack;
  std::vector<Address> links;
  std::vector<State> edges;

  void start(Execution &, State &);
  void finish(symbolic::LoopValidation &);
};
} // namespace graphc::detail::machine
