#include "../../lib/Verification/Reachability.h"
#include <algorithm>
#include <array>
#include <gtest/gtest.h>

namespace graphc::test {
namespace {
using detail::finite::Network;
// Independent transitive-closure oracle. Try every deterministic two-event
// machine on three reachable states and every subset for the avoiding suffix.
TEST(Temporal, EveryThreeStateMachineAgreesWithTransitiveClosure) {
  constexpr size_t n = 3;
  auto closure = [](const Network &g, const std::vector<bool> &ok) {
    std::array<std::array<bool, n>, n> reach{};
    for (auto edge : g.arcs)
      if (ok[edge.from] && ok[edge.to])
        reach[edge.from][edge.to] = true;
    for (size_t k = 0; k < n; ++k)
      for (size_t i = 0; i < n; ++i)
        for (size_t j = 0; j < n; ++j)
          reach[i][j] |= reach[i][k] && reach[k][j];
    return reach;
  };
  size_t checked = 0;
  for (size_t code = 0; code < 729; ++code) {
    Network net(n);
    auto digits = code;
    for (size_t i = 0; i < 6; ++i) {
      net.add(i / 2, digits % n, i % 2);
      digits /= n;
    }
    auto all = closure(net, {true, true, true});
    if (!all[0][1] || !all[0][2])
      continue;
    for (unsigned mask = 1; mask < 8; ++mask) {
      std::vector<bool> ok{bool(mask & 1), bool(mask & 2), bool(mask & 4)};
      auto reach = closure(net, ok);
      for (size_t seed = 0; seed < n; ++seed)
        for (unsigned bits = 0; bits < 4; ++bits) {
          std::set<size_t> fair;
          if (bits & 1)
            fair.insert(0);
          if (bits & 2)
            fair.insert(1);
          bool possible = false;
          for (size_t vertex = 0; vertex < n; ++vertex) {
            if (!reach[seed][vertex] || !reach[vertex][vertex])
              continue;
            auto remaining = fair;
            for (auto arc : net.arcs)
              if (reach[vertex][arc.from] && reach[arc.to][vertex])
                remaining.erase(arc.label);
            possible |= remaining.empty();
          }
          ++checked;
          auto witness = net.lasso(ok, {seed}, fair);
          ASSERT_EQ(witness.has_value(), possible)
              << code << " " << mask << " " << seed << " " << bits;
          if (!witness)
            continue;
          ASSERT_TRUE(witness->trigger && witness->repeatFrom);
          ASSERT_LE(*witness->trigger, *witness->repeatFrom);
          ASSERT_LT(*witness->repeatFrom, witness->edges.size());
          auto remaining = fair;
          size_t current = 0, anchor = n;
          for (size_t i = 0; i < witness->edges.size(); ++i) {
            auto arc = net.arcs.at(witness->edges[i]);
            ASSERT_EQ(current, arc.from);
            if (i == *witness->trigger)
              ASSERT_EQ(current, seed);
            if (i >= *witness->trigger)
              ASSERT_TRUE(ok[current]);
            if (i == *witness->repeatFrom)
              anchor = current;
            if (i >= *witness->repeatFrom)
              remaining.erase(arc.label);
            current = arc.to;
          }
          ASSERT_EQ(current, anchor);
          ASSERT_TRUE(remaining.empty());
        }
    }
  }
  EXPECT_GT(checked, 20000u);
}
} // namespace
} // namespace graphc::test
