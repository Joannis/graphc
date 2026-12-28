#include "graphc/API/Session.h"
#include "../TestStore.h"
#include "graphc/API/JSON.h"
#include <cstdio>
#include <gtest/gtest.h>
#include <limits>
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

TEST(Wire, StrictNumericJSONAndBoundedFrames) {
  auto value = parseJSON(R"({"int":-9223372036854775808,"z":[true,null,"Δ","\u03b1"]})");
  EXPECT_EQ(value.at("int").integer(), INT64_MIN);
  EXPECT_EQ(value.at("z").array().at(3).string(), "α");
  EXPECT_EQ(parseJSON(R"("\ud83d\ude00")").string(), "😀");
  EXPECT_EQ(parseJSON(R"("\\uD800")").string(), "\\uD800");
  for (auto input : {R"("\ud800")", R"("\ud800\uD800")", R"("\uDC00")", R"("\uDBFF\u1234")",
                     R"({"\udfff":false})", R"("\uD80")"})
    EXPECT_THROW(parseJSON(input), Error) << input;
  EXPECT_EQ(parseJSON(json(value)), value);
  EXPECT_EQ(parseJSON("9223372036854775808").unsignedInteger(), uint64_t{1} << 63);
  EXPECT_EQ(parseJSON("18446744073709551615").unsignedInteger(), UINT64_MAX);
  EXPECT_EQ(parseJSON("-0.0"), Value(0.0));
  EXPECT_NE(parseJSON("0.0"), Value(0));
  EXPECT_EQ(parseJSON("1e+1"), Value(10.0));
  EXPECT_EQ(parseJSON("1.7976931348623157E308"), Value(std::numeric_limits<double>::max()));
  EXPECT_EQ(parseJSON("5e-324"), Value(std::numeric_limits<double>::denorm_min()));
  for (const auto &number : Array{1.0, 0.0, 1e-300, -1.125, UINT64_MAX, INT64_MIN})
    EXPECT_EQ(parseJSON(json(number)), number);
  for (auto input : {"",
                     "1.",
                     ".0",
                     "00.5",
                     "+2",
                     "-.3",
                     "1e",
                     "1E-",
                     "1e+-1",
                     "1.e2",
                     "1e309",
                     "1e-400",
                     "NaN",
                     "inf",
                     "0x1p3",
                     "-9223372036854775809",
                     "18446744073709551616",
                     "01",
                     "[1,]",
                     "{\"a\":1,\"a\":2}",
                     "true false",
                     "\"unfinished",
                     "\"\\z\"",
                     "{\"x\":[}"}) {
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

TEST(Wire, Binary64ConversionRoundsOnceAndRejectsOutOfRange) {
  EXPECT_EQ(parseJSON("1.00000000000000011102230246251565404236316680908203125"),
            Value(1.0)); // exact midpoint, ties to even
  EXPECT_EQ(parseJSON("1.00000000000000011102230246251565404236316680908203126"),
            Value(1.0000000000000002));
  EXPECT_EQ(parseJSON("2.4703282292062328e-324"),
            Value(std::numeric_limits<double>::denorm_min()));
  EXPECT_EQ(parseJSON("-5e-324"), Value(-std::numeric_limits<double>::denorm_min()));
  EXPECT_EQ(parseJSON("0.0e-9999"), Value(0.0));
  for (auto number : {"2.4703282292062327e-324", "-1e-400", "1.7976931348623159e308"})
    EXPECT_THROW(parseJSON(number), Error) << number;
}

TEST(Wire, EscapedSurrogatePairsRoundTripAcrossAllUnicodePlanes) {
  EXPECT_EQ(parseJSON(R"("\"\\\/\b\f\n\r\t\u0000")").string(),
            std::string("\"\\/\b\f\n\r\t\0", 9));
  auto text = Type::string(1);
  for (unsigned plane = 1; plane <= 16; ++plane) {
    for (unsigned offset : {0u, 1u, 0x3ffu, 0x400u, 0x7fffu, 0xffffu}) {
      unsigned point = (plane << 16) + offset;
      unsigned pair = point - 0x10000;
      char input[24];
      std::snprintf(input, sizeof(input), R"("\u%04x\u%04x")", 0xd800 + (pair >> 10),
                    0xdc00 + (pair & 0x3ff));
      auto raw = text.expand(std::vector<int64_t>{1, point});
      EXPECT_EQ(parseJSON(input), raw) << input;
      EXPECT_EQ(parseJSON(json(raw)), raw);
      EXPECT_THROW(parseJSON("{" + json(raw) + ":1," + input + ":2}"), Error);
    }
  }
}

TEST(Session, LiveWorkerFailureLeavesGenerationAndStateUnchanged) {
  Store store(":memory:");
  auto tx = store.begin();
  const Signature sig{{Type::I64, Type::I64},
                      Type::record({{"action", Type::I64}, {"state", Type::I64}})};
  tx.put(makeFunction(NodeID::parse(a), sig,
                      Array{"record", Object{{"action", x}, {"state", x}}}));
  tx.put(makeFunction(NodeID::parse(b), Signature{{Type::I64}, Type::I64}, x));
  (void)tx.commit();
  Session host(store, {.runner = Runner{"/graphc-tests/no-worker"}});
  auto started = host.call("graph.live_start", Object{{"id", a}, {"state", 7}});
  Object handle{{"instance", started.at("instance")}};
  auto initial = host.call("graph.live_status", handle);
  auto operation = handle;
  operation["sequence"] = 0;
  operation["generation"] = 1;
  operation["event"] = 13;
  EXPECT_THROW(host.call("graph.live_step", operation), Error);
  EXPECT_EQ(host.call("graph.live_status", handle), initial);
  operation.erase("event");
  operation["migration"] = b;
  EXPECT_THROW(host.call("graph.reload", operation), Error);
  EXPECT_EQ(host.call("graph.live_status", handle), initial);
}

TEST(Session, ToolSelectionValidatesCatalogAndCompositeOperations) {
  EXPECT_TRUE(ToolSelection{}.all());
  EXPECT_EQ(ToolSelection{}.catalog(), Session::tools());
  for (auto list : {"", "graph.search,", ",graph.query", "graph.begin,,graph.search",
                    "graph.begin,graph.begin", "graph.unknown", "graph.batch",
                    "graph.stage_review,graph.preview,graph.create",
                    "graph.stage_review,graph.batch,graph.create",
                    "graph.extract,graph.mutate", "graph.extract,graph.create"}) {
    EXPECT_THROW((void)ToolSelection(list), Error) << list;
  }
  EXPECT_NO_THROW((void)ToolSelection("graph.extract,graph.create,graph.mutate"));
  ToolSelection limited("graph.batch,graph.begin,graph.preview,graph.create,"
                        "graph.stage_review,graph.search");
  EXPECT_FALSE(limited.all());
  EXPECT_TRUE(limited.includes("graph.create"));
  EXPECT_FALSE(limited.includes("graph.remove"));
  EXPECT_FALSE(limited.includes("graph.unknown"));
  EXPECT_EQ(limited.catalog().size(), 6u);
  auto reversed = ToolSelection("graph.search,graph.stage_review,graph.create,"
                                "graph.preview,graph.begin,graph.batch");
  EXPECT_EQ(limited.catalog(), reversed.catalog());
  for (const auto &tool : limited.catalog()) {
    auto name = tool.at("name").string();
    EXPECT_TRUE(limited.includes(name));
    if (name == "graph.batch" || name == "graph.preview") {
      auto &changes = tool.at("inputSchema").at("properties").at("changes");
      EXPECT_EQ(changes.at("items").at("properties").at("op").at("enum"),
                Value(Array{"graph.create"}));
    }
  }
}

TEST(Session, DisabledChangesStayDisabledInsideAtomicBatchesAndPreviews) {
  Store store(":memory:");
  SessionOptions options{runner};
  options.tools = ToolSelection("graph.batch,graph.begin,graph.preview,graph.create,"
                                "graph.stage_review,graph.search");
  Session limited(store, options);
  Session other(store, {runner});
  auto token = limited.call("graph.begin").at("tx");
  auto remove = Object{{"id", a}, {"tx", token}};
  EXPECT_THROW(limited.call("graph.remove", remove), Error);
  Object args{{"tx", token},
              {"changes", Array{create(a, x), Object{{"op", "graph.remove"},
                                                     {"args", Object{{"id", a}}}}}}};
  EXPECT_THROW(limited.call("graph.batch", args), Error);
  EXPECT_THROW(limited.call("graph.preview", args), Error);
  Object view{{"tx", token}};
  EXPECT_EQ(limited.call("graph.search", view).at("total"), Value(0));
  args["changes"] = Array{create(a, x)};
  auto review = limited.call("graph.preview", args).at("review");
  limited.call("graph.stage_review", Object{{"tx", token}, {"review", review}});
  EXPECT_EQ(limited.call("graph.search", view).at("total"), Value(1));
  EXPECT_THROW(limited.call("graph.commit", view), Error);
  EXPECT_EQ(other.call("graph.search").at("total"), Value(0));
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

TEST(Session, NamedBatchPinsForwardCallsAndLeavesOnlyLogicalIDs) {
  Store store(":memory:");
  Session api(store, {runner});
  Array named{create("$left", Array{"call", "$right", x}),
              create("$right", Array{"call", "$left", x})};
  Array explicitIDs{create(a, Array{"call", b, x}), create(b, Array{"call", a, x})};
  Object refs{{"left", a}, {"right", b}};
  auto direct = api.call("graph.preview", Object{{"changes", explicitIDs}});
  auto review = api.call("graph.preview", Object{{"changes", named}, {"refs", refs}});
  EXPECT_FALSE(direct.find("refs"));
  EXPECT_EQ(review.at("refs"), Value(refs));
  EXPECT_FALSE(review.find("generated"));
  EXPECT_EQ(review.at("snapshot"), direct.at("snapshot"));
  EXPECT_NE(review.at("review"), direct.at("review"));
  auto tx = api.call("graph.begin").at("tx");
  auto stage = [&](Object names) {
    return api.call("graph.batch", Object{{"tx", tx},
                                          {"changes", named},
                                          {"if_review", review.at("review")},
                                          {"refs", names}});
  };
  auto extra = refs;
  extra["other"] = a;
  EXPECT_THROW(stage(extra), Error);
  EXPECT_THROW(stage({{"left", a}}), Error);
  EXPECT_THROW(stage({{"left", b}, {"right", a}}), Error);
  EXPECT_EQ(api.call("graph.search", Object{{"tx", tx}}).at("total"), 0);
  auto staged = stage(refs);
  EXPECT_EQ(staged.at("snapshot"), direct.at("snapshot"));
  EXPECT_EQ(staged.at("refs"), review.at("refs"));
  auto node =
      api.call("graph.query", Object{{"tx", tx}, {"id", a}, {"fields", Array{"body"}}});
  EXPECT_EQ(node.at("body"), Value(Array{"call", b, x}));
  EXPECT_TRUE(store.head().nodes().empty());
}

TEST(Session, InvalidBatchReferencesNeverPartiallyStage) {
  Store store(":memory:");
  SessionOptions options{runner};
  options.access = Access::Specification;
  Session api(store, options);
  auto tx = api.call("graph.begin").at("tx");
  auto stage = [&](Array changes, Object refs = {}) {
    return api.call("graph.batch", Object{{"tx", tx}, {"changes", changes}, {"refs", refs}});
  };
  auto one = create("$item", x);
  for (auto bad : {"$", "$@", "$123", "$x.y", "$$x", "$a b", "$_private", "$é"})
    EXPECT_THROW(stage({one, create(bad, x)}), Error) << bad;
  EXPECT_THROW(stage({one, create("$" + std::string(64, 'x'), x)}), Error);
  EXPECT_THROW(stage({one}, {{"item", "$another"}}), Error);
  EXPECT_THROW(stage({one}, {{"$item", a}}), Error);
  EXPECT_THROW(stage({one, one}), Error);
  EXPECT_THROW(stage({one, create("$other", x)}, {{"item", a}, {"other", a}}), Error);
  EXPECT_THROW(stage({create(b, Array{"call", "$missing", x})}), Error);
  EXPECT_THROW(stage({one, create(b, Array{"const", "$missing"})}), Error);
  Object many;
  for (size_t i = 0; i < 256; ++i)
    many["label" + std::to_string(i)] = b;
  EXPECT_THROW(stage({one}, many), Error);
  many["item"] = a;
  EXPECT_THROW(stage({one}, many), Error);
  EXPECT_EQ(api.call("graph.search", Object{{"tx", tx}}).at("total"), 0);
  many.erase("label0");
  EXPECT_EQ(stage({one}, many).at("refs"), Value(many));
  auto remove = Object{{"op", "graph.remove"}, {"args", Object{{"id", "$item"}}}};
  EXPECT_THROW(stage({remove}), Error);
  EXPECT_EQ(api.call("graph.search", Object{{"tx", tx}}).at("total"), 1);
  stage({remove}, {{"item", a}});
  EXPECT_EQ(api.call("graph.search", Object{{"tx", tx}}).at("total"), 0);
}

TEST(Session, StageReviewBindsDraftAndReplaysEveryGeneratedUUID) {
  Store store(":memory:");
  Session api(store, {runner}), other(store, {runner});
  auto start = [&](Session &session) { return session.call("graph.begin").at("tx"); };
  auto tx = start(api), second = start(api);
  Array items{
      create("$inc", Array{"add", x, 1}),
      Object{{"op", "graph.add_test"},
             {"args", Object{{"subject", "$inc"}, {"args", Array{41}}, {"expected", 42}}}}};
  auto plan = api.call("graph.preview", Object{{"tx", tx}, {"changes", items}});
  auto review = plan.at("review");
  auto stage = [&](Session &session, Value token) {
    return session.call("graph.stage_review", Object{{"tx", token}, {"review", review}});
  };
  EXPECT_THROW(stage(api, second), Error);
  EXPECT_THROW(stage(other, start(other)), Error);
  auto staged = stage(api, tx);
  EXPECT_TRUE(staged.at("staged").boolean());
  EXPECT_EQ(staged.at("snapshot"), plan.at("snapshot"));
  EXPECT_EQ(staged.at("change_count"), 2);
  EXPECT_EQ(staged.at("staging_stats").at("query_executions"), 0);
  EXPECT_FALSE(staged.find("refs") || staged.find("generated") || staged.find("changes"));
  EXPECT_THROW(stage(api, tx), Error);
  auto test = plan.at("generated").array().front().at("id");
  auto row = api.call("graph.query", Object{{"id", test}, {"tx", tx}});
  EXPECT_EQ(row.at("payload").at("subject"), plan.at("refs").at("inc"));
  EXPECT_EQ(api.call("graph.search", Object{{"tx", second}}).at("total"), 0);
  EXPECT_TRUE(store.head().nodes().empty());
  EXPECT_TRUE(api.call("graph.commit", Object{{"tx", tx}}).at("ok").boolean());
}

TEST(Session, StageReviewCannotOverwriteNewWorkOrApplySupersededEdits) {
  Store store(":memory:");
  Session api(store, {runner});
  auto tx = api.call("graph.begin").at("tx");
  auto stage = [&](Value pin) {
    return api.call("graph.stage_review", Object{{"tx", tx}, {"review", pin}});
  };
  auto preview = [&](Value body) {
    return api.call("graph.preview", Object{{"changes", Array{create(a, body)}}})
        .at("review");
  };
  auto first = preview(x);
  auto current = preview(42);
  EXPECT_THROW(stage(first), Error);
  EXPECT_THROW(stage(hash("forged", "").hex()), Error);
  EXPECT_EQ(api.call("graph.diff", Object{{"tx", tx}}).at("total"), 0);
  api.call("graph.batch", Object{{"tx", tx}, {"changes", Array{create(b, x)}}});
  EXPECT_THROW(stage(current), Error);
  EXPECT_EQ(api.call("graph.search", Object{{"tx", tx}}).at("items").array().front().at("id"),
            b);
  auto good = api.call("graph.preview", Object{{"changes", Array{create(a, x)}}, {"tx", tx}});
  Value pin = good.at("review");
  api.call("graph.abort", Object{{"tx", tx}});
  tx = api.call("graph.begin").at("tx");
  EXPECT_THROW(stage(pin), Error);
  EXPECT_TRUE(store.head().nodes().empty());
}

TEST(Session, StageReviewRejectsChangedMetadataEvenWithTheSameSemanticDigest) {
  Store store(":memory:");
  Session api(store, {runner});
  auto tx = api.call("graph.begin").at("tx");
  api.call("graph.batch", Object{{"tx", tx}, {"changes", Array{create(a, x)}}});
  auto rename =
      Object{{"op", "graph.mutate"}, {"args", Object{{"id", a}, {"name", "chosen"}}}};
  auto plan = api.call("graph.preview", Object{{"tx", tx}, {"changes", Array{rename}}});
  EXPECT_EQ(plan.at("before"), plan.at("snapshot"));
  api.call("graph.mutate", Object{{"tx", tx}, {"id", a}, {"name", "different"}});
  try {
    api.call("graph.stage_review", Object{{"tx", tx}, {"review", plan.at("review")}});
    FAIL();
  } catch (const Error &error) {
    EXPECT_EQ(error.code, "conflict");
  }
  EXPECT_EQ(api.call("graph.query", Object{{"tx", tx}, {"id", a}}).at("name"), "different");
}

TEST(Session, PreviewPinsBranchDraftAndOrderedBatchWithoutStagingAnything) {
  Store store(":memory:");
  Session api(store, {runner});
  store.branch("other", store.headID());
  auto tx = api.call("graph.begin").at("tx");
  Array changes{create(a, Array{"call", b, x}), create(b, x)};
  auto preview = api.call("graph.preview", Object{{"changes", changes}, {"limit", 1}});
  EXPECT_FALSE(preview.at("staged").boolean());
  EXPECT_EQ(preview.at("base").integer(), store.headID());
  EXPECT_EQ(preview.at("impact").at("compile_candidates").integer(), 2);
  EXPECT_EQ(preview.at("impact").at("objects").at("absent").integer(), 2);
  EXPECT_EQ(preview.at("staging_stats").at("test_executions").integer(), 0);
  EXPECT_EQ(preview.at("staging_stats").at("compilation_executions").integer(), 0);
  EXPECT_EQ(preview.at("staging_stats").at("solver_checks").integer(), 0);
  EXPECT_EQ(preview.at("next").integer(), 1);
  auto review = preview.at("review");
  auto page = api.call(
      "graph.preview",
      Object{{"changes", changes}, {"offset", 1}, {"tx", tx}, {"if_review", review}});
  EXPECT_EQ(page.at("review"), review);
  EXPECT_NE(page.at("items"), preview.at("items"));
  EXPECT_EQ(page.at("impact"), preview.at("impact"));
  auto elsewhere =
      api.call("graph.preview", Object{{"changes", changes}, {"branch", "other"}});
  EXPECT_EQ(elsewhere.at("snapshot"), preview.at("snapshot"));
  EXPECT_NE(elsewhere.at("review"), review);
  auto stage = [&](const Array &items, const Value &pin) {
    return api.call("graph.batch",
                    Object{{"tx", tx}, {"changes", items}, {"if_review", pin}});
  };
  EXPECT_THROW(stage(changes, elsewhere.at("review")), Error);
  EXPECT_THROW(stage(Array{changes[1], changes[0]}, review), Error);
  EXPECT_THROW(stage(Array{changes[0], create(b, 5)}, review), Error);
  EXPECT_THROW(stage(changes, "bad"), Error);
  EXPECT_TRUE(store.head().nodes().empty());
  EXPECT_EQ(api.call("graph.search", Object{{"tx", tx}}).at("total").integer(), 0);
  auto staged = stage(changes, review);
  EXPECT_EQ(staged.at("snapshot"), preview.at("snapshot"));
  EXPECT_EQ(staged.at("staging_stats").at("query_executions").integer(), 0);
  EXPECT_EQ(api.call("graph.search", Object{{"tx", tx}}).at("total").integer(), 2);
  EXPECT_TRUE(store.head().nodes().empty());

  Array rename{
      Object{{"op", "graph.mutate"}, {"args", Object{{"id", a}, {"name", "target"}}}}};
  auto initial = api.call("graph.preview", Object{{"changes", rename}, {"tx", tx}});
  EXPECT_EQ(initial.at("before"), initial.at("snapshot"));
  EXPECT_EQ(initial.at("impact").at("compile_candidates").integer(), 0);
  // A rename keeps all semantic digests. Both old and new metadata matter
  // to the review of this specific edit.
  api.call("graph.mutate", Object{{"tx", tx}, {"id", a}, {"name", "intervening"}});
  EXPECT_THROW(stage(rename, initial.at("review")), Error);
  auto revised = api.call("graph.preview", Object{{"changes", rename}, {"tx", tx}});
  EXPECT_NE(revised.at("review"), initial.at("review"));
  EXPECT_EQ(revised.at("snapshot"), initial.at("snapshot"));
  stage(rename, revised.at("review"));
  EXPECT_EQ(api.call("graph.query", Object{{"id", a}, {"tx", tx}}).at("name"), "target");
  api.call("graph.abort", Object{{"tx", tx}});
  EXPECT_TRUE(store.head().nodes().empty());
}

TEST(Session, PreviewSharesFunctionSelectionWithTheCompilerAndRespectsPermissions) {
  Store store(":memory:");
  Session api(store, {runner});
  auto tx = api.call("graph.begin").at("tx");
  auto c = NodeID::named("c").str();
  Array seed{create(a, Array{"call", b, x}), create(b, x), create(c, Array{"call", a, x})};
  api.call("graph.batch", Object{{"tx", tx}, {"changes", seed}});
  api.call("graph.commit", Object{{"tx", tx}});
  api.call("graph.compile");
  auto change = [&](Value payload) {
    return Object{
        {"changes", Array{Object{{"op", "graph.mutate"},
                                 {"args", Object{{"id", b}, {"payload", payload}}}}}}};
  };
  auto input = create(b, x).at("args").at("payload").object();
  input["effects"] = Array{"input"};
  EXPECT_THROW(api.call("graph.preview", change(input)), Error);
  SessionOptions options{runner};
  options.access = Access::Specification;
  Session editor(store, options);
  auto report = editor.call("graph.preview", change(input));
  auto &impact = report.at("impact");
  EXPECT_EQ(impact.at("bindings").integer(), 1);
  EXPECT_EQ(impact.at("compile_candidates").integer(), 2);
  EXPECT_EQ(impact.at("possible_weakenings").integer(), 1);
  EXPECT_EQ(impact.at("objects").at("stale").integer(), 2);
  EXPECT_EQ(report.at("total").integer(), 2);
  for (auto &row : report.at("items").array()) {
    EXPECT_NE(row.at("id"), c);
    EXPECT_TRUE(row.at("compile").find("previous"));
    if (row.at("id") == a) {
      EXPECT_EQ(row.at("changes"), Array{"call_interface"});
    }
  }
  EXPECT_TRUE(api.call("graph.verify").at("ok").boolean());
  options.cache = CacheMode::Disabled;
  Session disabled(store, options);
  auto noCache = disabled.call("graph.preview", change(input));
  EXPECT_FALSE(noCache.at("impact").at("cache_checked").boolean());
  EXPECT_EQ(noCache.at("impact").at("objects").at("disabled").integer(), 2);
  EXPECT_FALSE(noCache.at("impact").find("evidence_invalidated"));
  EXPECT_EQ(noCache.at("review"), report.at("review"));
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

TEST(Session, IndirectPredicateEditCannotBypassAnExistingAssertion) {
  Store store(":memory:");
  auto tx = store.begin();
  auto leaf = NodeID::parse(a), test = NodeID::parse(b),
       subject = NodeID::named("guard.subject");
  auto value = NodeID::named("guard.value");
  Signature predicate{{Type::I64}, Type::Bool}, unary{{Type::I64}, Type::I64};
  tx.put(makeFunction(leaf, predicate, Array{"lt", x, 10}));
  tx.put(makeFunction(test, predicate, Array{"call", a, x}));
  tx.put(makeFunction(value, unary, x));
  tx.put(makeFunction(subject, unary,
                      Array{"assert", Array{"call", b, x}, Array{"call", value.str(), x}}));
  auto initial = tx.commit();
  Engine before(store, initial);
  registerVerification(before, Target::native(), runner);
  EXPECT_THROW(runner.execute(before, subject, {15}), Error);

  Session author(store, {runner});
  auto token = author.call("graph.begin").at("tx");
  auto replace = [&](Session &session, const Value &draft, NodeID id, const Value &body) {
    return session.call("graph.mutate",
                        Object{{"id", id.str()}, {"body", body}, {"tx", draft}});
  };
  EXPECT_THROW(replace(author, token, leaf, true), Error);
  EXPECT_THROW(replace(author, token, test, true), Error);
  EXPECT_EQ(author.call("graph.diff", Object{{"tx", token}}).at("total"), 0);
  EXPECT_NO_THROW(replace(author, token, value, Array{"add", x, 1}));
  EXPECT_TRUE(author.call("graph.commit", Object{{"tx", token}}).at("ok").boolean());

  SessionOptions options{runner};
  options.access = Access::Specification;
  Session reviewer(store, options);
  auto draft = reviewer.call("graph.begin").at("tx");
  replace(reviewer, draft, leaf, true);
  auto diff = reviewer.call("graph.diff", Object{{"tx", draft}});
  ASSERT_EQ(diff.at("items").array().size(), 1u);
  const auto &row = diff.at("items").array().front();
  EXPECT_EQ(row.at("id"), a);
  EXPECT_EQ(row.at("changes"), (Array{"implementation", "assertion_dependency"}));
  ASSERT_NE(row.find("possible_weakening"), nullptr);
  EXPECT_TRUE(row.at("possible_weakening").boolean());
  auto after = reviewer.call(
      "graph.execute", Object{{"tx", draft}, {"id", subject.str()}, {"args", Array{15}}});
  EXPECT_EQ(after.at("result"), 16);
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
TEST(Session, CancelledAndExpiredProofGatedReviewsKeepTheDraftAndReview) {
  Store store(":memory:");
  Session api(store, {.runner = runner, .proofGatedEdits = true});
  auto tx = api.call("graph.begin").at("tx");
  Object draft{{"tx", tx}};
  auto before = api.call("graph.diff", draft);
  auto preview =
      api.call("graph.preview", Object{{"tx", tx}, {"changes", Array{create(a, x)}}});
  Object review{{"tx", tx}, {"review", preview.at("review")}};
  std::atomic<bool> cancelled{true};
  using Clock = std::chrono::steady_clock;
  auto reject = [&](const std::atomic<bool> *flag, Clock::time_point deadline,
                    std::string_view code) {
    try {
      api.call("graph.stage_review", review, flag, deadline);
      ADD_FAILURE() << "Expected " << code;
    } catch (const Error &error) {
      EXPECT_EQ(error.code, code);
    }
    EXPECT_EQ(api.call("graph.diff", draft), before);
  };
  reject(&cancelled, Clock::time_point::max(), "cancelled");
  reject(nullptr, Clock::now(), "timeout");
  auto staged = api.call("graph.stage_review", review);
  EXPECT_TRUE(staged.at("staged").boolean());
  EXPECT_EQ(staged.at("snapshot"), preview.at("snapshot"));
}

TEST(Session, UnexpectedArgumentErrorListsValidNames) {
  Store store(":memory:");
  Session api(store, {runner});
  auto tx = api.call("graph.begin", Object{});
  auto token = tx.at("tx").string();

  // Test graph.query with unexpected argument
  try {
    api.call("graph.query", Object{{"tx", token}, {"id", a}, {"bogus_field", 42}});
    FAIL() << "Expected Error for unexpected argument";
  } catch (const Error &e) {
    EXPECT_EQ(e.code, "field");
    std::string msg = e.what();
    EXPECT_NE(msg.find("unexpected argument 'bogus_field'"), std::string::npos);
    EXPECT_NE(msg.find("valid fields: id, fields"), std::string::npos);
  }

  // Test graph.search with unexpected argument
  try {
    api.call("graph.search", Object{{"tx", token}, {"query", "test"}});
    FAIL() << "Expected Error for unexpected argument";
  } catch (const Error &e) {
    EXPECT_EQ(e.code, "field");
    std::string msg = e.what();
    EXPECT_NE(msg.find("unexpected argument 'query'"), std::string::npos);
    EXPECT_NE(msg.find("valid fields: text, kind, match"), std::string::npos);
  }

  api.call("graph.abort", Object{{"tx", token}});
}

} // namespace
} // namespace graphc::test
