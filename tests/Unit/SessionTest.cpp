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
  EXPECT_EQ(parseJSON(R"("\ud83d\ude00")").string(), "😀");
  EXPECT_EQ(parseJSON(R"("\\uD800")").string(), "\\uD800");
  for (auto input : {R"("\ud800")", R"("\ud800\uD800")", R"("\uDC00")", R"("\uDBFF\u1234")",
                     R"({"\udfff":false})", R"("\uD80")"})
    EXPECT_THROW(parseJSON(input), Error) << input;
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
  EXPECT_FALSE(next.find("next"));
  auto beyond = api.call("graph.search", Object{{"tx", token}, {"offset", INT64_MAX}});
  EXPECT_TRUE(beyond.at("items").array().empty());
  EXPECT_EQ(beyond.at("total").integer(), 2);
  EXPECT_FALSE(beyond.find("next"));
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

TEST(Session, NodeHistoryPagesStayPinnedAndDiffHandlesIndependentKinds) {
  Store store(":memory:");
  Session api(store, {runner});
  api.call("graph.branch", Object{{"name", "other"}});
  auto insert = [&](std::string branch, Value change) {
    auto tx = api.call("graph.begin", Object{{"branch", branch}}).at("tx");
    api.call("graph.batch", Object{{"tx", tx}, {"changes", Array{change}}});
    return api.call("graph.commit", Object{{"tx", tx}}).at("committed").integer();
  };
  auto start = insert("main", create(a, x));
  auto side = insert("other", Object{{"op", "graph.create"},
                                     {"args", Object{{"id", a},
                                                     {"kind", "constant"},
                                                     {"payload", Object{{"value", 10}}}}}});
  auto edit = [&](int n) {
    return insert("main",
                  Object{{"op", "graph.mutate"}, {"args", Object{{"id", a}, {"body", n}}}});
  };
  auto changed = edit(1);
  auto first = api.call("graph.history", Object{{"id", a}, {"limit", 1}});
  EXPECT_EQ(first.at("head").integer(), changed);
  ASSERT_EQ(first.at("items").array().size(), 1u);
  EXPECT_EQ(first.at("items").array().front().at("changes"), Value(Array{"revision"}));
  edit(2);
  auto second = api.call("graph.history", Object{{"id", a},
                                                 {"snapshot", first.at("head")},
                                                 {"offset", first.at("next")},
                                                 {"limit", 1}});
  EXPECT_EQ(second.at("total").integer(), 2);
  ASSERT_EQ(second.at("items").array().size(), 1u);
  auto &added = second.at("items").array().front();
  EXPECT_EQ(added.at("commit").integer(), start);
  EXPECT_EQ(added.at("changes"), Value(Array{"added"}));
  EXPECT_EQ(added.at("revision"), first.at("items").array().front().at("previous"));
  auto diff = api.call("graph.diff", Object{{"from", start}, {"snapshot", side}});
  ASSERT_EQ(diff.at("items").array().size(), 1u);
  const auto &item = diff.at("items").array().front();
  EXPECT_TRUE(item.at("possible_weakening").boolean());
  EXPECT_EQ(item.at("previous_kind").string(), "function");
  EXPECT_EQ(item.at("kind").string(), "constant");
  EXPECT_THROW(api.call("graph.history", Object{{"branch", "main"}, {"snapshot", side}}),
               Error);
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
  auto main = change(left, "main", a, 1);
  auto feature = change(right, "feature", b, 2);
  auto heads = s1.branches();
  ASSERT_EQ(heads.size(), 2u);
  EXPECT_EQ(heads[0].name, "feature");
  EXPECT_EQ(heads[0].commit, feature.at("committed").integer());
  EXPECT_EQ(heads[0].digest.hex(), feature.at("snapshot").string());
  EXPECT_EQ(heads[1].name, "main");
  EXPECT_EQ(heads[1].commit, main.at("committed").integer());
  auto token = left.call("graph.begin").at("tx");
  EXPECT_THROW(left.call("graph.merge", Object{{"tx", token},
                                               {"source", "feature"},
                                               {"if_source", initial.at("committed")}}),
               Error);
  EXPECT_EQ(left.call("graph.diff", Object{{"tx", token}}).at("total").integer(), 0);
  auto merged = left.call(
      "graph.merge",
      Object{{"tx", token}, {"source", "feature"}, {"if_source", feature.at("committed")}});
  ASSERT_TRUE(merged.at("ok").boolean());
  EXPECT_EQ(merged.at("source_commit"), feature.at("committed"));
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
  auto other = change(right, "conflict", b, 4);
  auto draft = left.call("graph.begin").at("tx");
  auto conflict = left.call("graph.merge", Object{{"tx", draft}, {"source", "conflict"}});
  EXPECT_FALSE(conflict.at("ok").boolean());
  EXPECT_EQ(conflict.at("source_commit"), other.at("committed"));
  EXPECT_EQ(conflict.at("conflicts"), Value(Array{b}));
  EXPECT_EQ(left.call("graph.diff", Object{{"tx", draft}}).at("total").integer(), 0);
}

TEST(Session, ExistingAssertionPredicateAndBranchAreProtected) {
  Store store(":memory:");
  auto positive = Array{"gt", x, 0};
  auto check = Array{"assert", Array{"lt", x, 10}, x};
  auto original = Array{"if", positive, check, 0};
  Session api(store, {runner});
  auto tx = api.call("graph.begin").at("tx");
  api.call("graph.batch", Object{{"tx", tx}, {"changes", Array{create(a, original)}}});
  ASSERT_TRUE(api.call("graph.commit", Object{{"tx", tx}}).at("ok").boolean());
  tx = api.call("graph.begin").at("tx");
  auto edit = [&](const Value &body) {
    return api.call("graph.mutate", Object{{"tx", tx}, {"id", a}, {"body", body}});
  };
  EXPECT_THROW(edit(x), Error);
  EXPECT_THROW(edit(Array{"if", positive, Array{"assert", true, x}, 0}), Error);
  EXPECT_THROW(edit(Array{"if", false, check, 0}), Error);
  EXPECT_THROW(edit(Array{"if", positive, 0, check}), Error);
  auto updated =
      Array{"if", positive, Array{"assert", Array{"lt", x, 10}, Array{"add", x, 1}}, 0};
  EXPECT_NO_THROW(edit(updated));
  EXPECT_TRUE(api.call("graph.commit", Object{{"tx", tx}}).at("ok").boolean());
  SessionOptions options{runner};
  options.access = Access::Specification;
  Session reviewer(store, options);
  auto allowed = reviewer.call("graph.begin").at("tx");
  reviewer.call("graph.mutate", Object{{"tx", allowed}, {"id", a}, {"body", x}});
  auto diff = reviewer.call("graph.diff", Object{{"tx", allowed}});
  ASSERT_EQ(diff.at("items").array().size(), 1u);
  const auto &row = diff.at("items").array().front();
  EXPECT_TRUE(row.at("possible_weakening").boolean());
  EXPECT_EQ(row.at("assertions_removed").integer(), 1);
  EXPECT_EQ(row.at("assertions_added").integer(), 0);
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
