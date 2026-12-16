#include "graphc/API/Session.h"
#include "../TestStore.h"
#include "graphc/API/JSON.h"
#include <gtest/gtest.h>
#include <sstream>

namespace graphc::test {
namespace {
const Runner runner{GRAPHC_RUNNER};
const auto a = NodeID::named("a").str(), b = NodeID::named("b").str();
const Value x = Array{"arg", 0};

Value create(const std::string &uuid, Value body) {
  return Object{
      {"op", "graph.create"},
      {"args", Object{{"kind", "function"},
                      {"id", uuid},
                      {"payload", Object{{"interface", Object{{"params", Array{"i64"}},
                                                              {"result", "i64"}}},
                                         {"body", std::move(body)},
                                         {"effects", Array{}}}}}}};
}

TEST(Wire, StrictIntegerJSONAndBoundedFrames) {
  auto value = parseJSON(R"({"int":-9223372036854775808,"z":[true,null,"Δ","\u03b1"]})");
  EXPECT_EQ(value.at("int").integer(), INT64_MIN);
  EXPECT_EQ(value.at("z").array().at(3).string(), "α");
  EXPECT_EQ(parseJSON(json(value)), value);
  for (auto input :
       {"", "1.0", "-9223372036854775809", "9223372036854775808", "01", "[1,]",
        "{\"a\":1,\"a\":2}", "true false", "\"unfinished", "\"\\z\"", "{\"x\":[}"}) {
    EXPECT_THROW(parseJSON(input), Error) << input;
  }
  EXPECT_THROW(parseJSON(std::string(200, '[') + std::string(200, ']')), Error);
  std::istringstream input(std::string(1024 * 1024 + 1, 'x') + "\n{}\n");
  std::string line;
  EXPECT_THROW(readFrame(input, line), Error);
  EXPECT_TRUE(readFrame(input, line));
  EXPECT_EQ(line, "{}");
  EXPECT_FALSE(readFrame(input, line));
}

TEST(Session, AtomicBatchReferencesAndSelectiveReads) {
  Store store(":memory:");
  Session api(store, {runner});
  auto token = api.call("graph.begin").at("tx");
  auto batch = [&](Value first, Value second) {
    return api.call("graph.batch", Object{{"tx", token}, {"changes", Array{first, second}}});
  };
  EXPECT_THROW(batch(create(a, x), create(b, false)), Error);
  EXPECT_EQ(api.call("graph.search", Object{{"tx", token}}).at("total").integer(), 0);
  batch(create(a, Array{"call", b, x}), create(b, Array{"call", a, x}));
  EXPECT_EQ(api.call("graph.search").at("total").integer(), 0);
  auto page = api.call("graph.search", Object{{"tx", token}, {"limit", 1}});
  EXPECT_EQ(page.at("next").integer(), 1);
  auto next = api.call("graph.search", Object{{"tx", token}, {"limit", 1}, {"offset", 1}});
  EXPECT_NE(page.at("items"), next.at("items"));
  EXPECT_EQ(api.call("graph.impact", Object{{"tx", token}, {"id", a}}).at("total").integer(),
            1);
  EXPECT_EQ(
      api.call("graph.dependencies", Object{{"tx", token}, {"id", a}}).at("total").integer(),
      1);
  auto selected = api.call("graph.query",
                           Object{{"tx", token}, {"id", a}, {"fields", Array{"interface"}}});
  EXPECT_TRUE(selected.find("interface"));
  EXPECT_FALSE(selected.find("payload"));
  EXPECT_THROW(api.call("graph.query", Object{{"tx", token}, {"id", a}, {"branch", "main"}}),
               Error);
  EXPECT_THROW(
      api.call("graph.mutate", Object{{"tx", token},
                                      {"id", a},
                                      {"body", x},
                                      {"if_revision", hash("example", "stale").hex()}}),
      Error);
  EXPECT_THROW(api.call("graph.commit", Object{{"tx", token}, {"force", true}}), Error);
  api.call("graph.abort", Object{{"tx", token}});
  EXPECT_THROW(api.call("graph.commit", Object{{"tx", token}}), Error);
  EXPECT_TRUE(store.head().nodes().empty());
}

TEST(Session, ConcurrencyAndThreeWayMerge) {
  TemporaryStore tmp;
  Store s1(tmp.file), s2(tmp.file);
  Session left(s1, {runner}), right(s2, {runner});
  auto original = left.call("graph.begin").at("tx");
  auto rival = right.call("graph.begin").at("tx");
  left.call("graph.batch",
            Object{{"tx", original}, {"changes", Array{create(a, x), create(b, x)}}});
  EXPECT_THROW(right.call("graph.query", Object{{"tx", original}, {"id", a}}), Error);
  auto initial = left.call("graph.commit", Object{{"tx", original}});
  EXPECT_THROW(right.call("graph.commit", Object{{"tx", rival}}), Error);
  left.call("graph.branch", Object{{"name", "feature"}});
  auto change = [&](Session &api, std::string branch, std::string uuid, int value) {
    auto token = api.call("graph.begin", Object{{"branch", branch}}).at("tx");
    api.call("graph.mutate", Object{{"tx", token}, {"id", uuid}, {"body", value}});
    return api.call("graph.commit", Object{{"tx", token}});
  };
  change(left, "main", a, 1);
  change(right, "feature", b, 2);
  auto token = left.call("graph.begin").at("tx");
  auto merged = left.call("graph.merge", Object{{"tx", token}, {"source", "feature"}});
  ASSERT_TRUE(merged.at("ok").boolean());
  EXPECT_EQ(merged.at("base"), initial.at("committed"));
  auto result = left.call("graph.commit", Object{{"tx", token}});
  EXPECT_TRUE(result.at("ok").boolean());
  auto diff = left.call("graph.diff", Object{{"from", initial.at("committed")}});
  EXPECT_EQ(diff.at("total").integer(), 2);
  auto current = s1.head();
  EXPECT_EQ(current.at(NodeID::parse(a)).payload.at("body").integer(), 1);
  EXPECT_EQ(current.at(NodeID::parse(b)).payload.at("body").integer(), 2);
  left.call("graph.branch", Object{{"name", "conflict"}});
  change(left, "main", b, 3);
  change(right, "conflict", b, 4);
  auto draft = left.call("graph.begin").at("tx");
  auto conflict = left.call("graph.merge", Object{{"tx", draft}, {"source", "conflict"}});
  EXPECT_FALSE(conflict.at("ok").boolean());
  EXPECT_EQ(conflict.at("conflicts"), Value(Array{b}));
  EXPECT_EQ(left.call("graph.diff", Object{{"tx", draft}}).at("total").integer(), 0);
}

TEST(Session, ReadOnlyProbeAndPermissionBoundary) {
  Store store(":memory:");
  SessionOptions options{runner};
  options.policy = Policy::Tested;
  Session api(store, options);
  auto tx = api.call("graph.begin").at("tx");
  api.call("graph.batch", Object{{"tx", tx}, {"changes", Array{create(a, x)}}});
  EXPECT_TRUE(
      api.call("graph.verify", Object{{"tx", tx}, {"policy", "default"}}).at("ok").boolean());
  EXPECT_FALSE(api.call("graph.commit", Object{{"tx", tx}}).at("ok").boolean());
  auto test =
      api.call("graph.add_test",
               Object{{"tx", tx}, {"subject", a}, {"args", Array{0}}, {"expected", 0}});
  auto testID = NodeID::parse(test.at("id").string());
  auto before = api.call("graph.diff", Object{{"tx", tx}});
  EXPECT_EQ(before.at("total").integer(), 2);
  auto checks = api.call("graph.verify", Object{{"tx", tx}});
  EXPECT_EQ(checks.at("stats").at("test_executions").integer(), 1);
  EXPECT_TRUE(api.call("graph.commit", Object{{"tx", tx}}).at("ok").boolean());
  Engine cached(store, store.head(), CacheMode::LookupOnly);
  registerVerification(cached, options.target, runner);
  EXPECT_TRUE(cachedEvidence(cached, testID));
  for (auto &[key, stats] : cached.statistics())
    EXPECT_EQ(stats.executions, 0u) << key;

  auto next = api.call("graph.begin").at("tx");
  EXPECT_THROW(api.call("graph.remove", Object{{"tx", next}, {"id", testID.str()}}), Error);
  EXPECT_THROW(api.call("graph.commit", Object{{"tx", next}, {"policy", "default"}}), Error);
  api.call("graph.mutate", Object{{"tx", next}, {"id", a}, {"body", 1}});
  auto delta = api.call("graph.diff", Object{{"tx", next}});
  for (const auto &row : delta.at("items").array()) {
    if (row.at("kind").string() == "test") {
      EXPECT_TRUE(row.find("previous_evidence"));
      EXPECT_FALSE(row.find("evidence"));
    }
  }
  auto failed = api.call("graph.commit", Object{{"tx", next}});
  EXPECT_FALSE(failed.at("ok").boolean());
  EXPECT_EQ(failed.at("stats").at("test_executions").integer(), 1);
  EXPECT_EQ(store.head().at(NodeID::parse(a)).payload.at("body"), x);
}
} // namespace
} // namespace graphc::test
