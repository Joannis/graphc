// Standalone probe for recursive Value construction, copying and comparison.
// This links only libc++, not GraphC, SQLite, LLVM/MLIR or Z3.
#include "graphc/Graph/Value.h"
#include <bit>
#include <iostream>
#include <random>
#include <string>

int main() {
  using namespace graphc;
  Value nested =
      Object{{"outer", Array{Object{{"inner", Array{Object{{"text", "hello"}}, 7}}}}}};
  auto nestedCopy = nested;
  if (nestedCopy != nested)
    return 1;
  std::mt19937_64 rng(0x6716);
  auto generate = [&](auto &self, int depth) -> Value {
    switch (rng() % (depth ? 7 : 5)) {
    case 0:
      return {};
    case 1:
      return (rng() & 1u) != 0;
    case 2:
      return std::bit_cast<int64_t>(rng());
    case 3:
      return std::string("example") + std::to_string(rng());
    case 4:
      return rng();
    case 5: {
      Array a;
      for (int n = rng() % 5; n; --n)
        a.push_back(self(self, depth - 1));
      return a;
    }
    default: {
      Object o;
      for (int n = rng() % 5; n; --n)
        o.emplace(std::to_string(rng()), self(self, depth - 1));
      return o;
    }
    }
  };
  for (int sample = 0; sample < 2000; ++sample) {
    auto value = generate(generate, 5);
    auto copy = value;
    if (copy != value)
      return 2;
  }
  std::cout << "OK: nested Value construction, copy and comparison\n";
}
