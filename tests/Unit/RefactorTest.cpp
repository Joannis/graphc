#include "graphc/API/Session.h"
#include "graphc/Semantics/Module.h"
#include <gtest/gtest.h>

namespace graphc::test {
namespace {
const Runner runner{GRAPHC_RUNNER};
const NodeID a = NodeID::named("a"), b = NodeID::named("b"), c = NodeID::named("c");
const Value x = Array{"arg", 0}, local = Array{"local", 0};
const Signature unary{{Type::I64}, Type::I64};

Object plan(Object step) { return {{"steps", Array{std::move(step)}}}; }

TEST(Structural, TypedCapturesRespectLexicalBindingsAndLiteralData) {
  Store store(":memory:");
  auto tx = store.begin();
  Value add = Array{"add", local, local};
  tx.put(makeFunction(a, unary, Array{"let", x, add}));
  tx.put(
      makeFunction(b, unary, Array{"add", Array{"let", 1, local}, Array{"let", 2, local}}));
  auto pair = Type::record({{"bind", Type::I64}, {"value", Type::I64}});
  auto data = Array{"literal", pair.value(), Object{{"bind", 5}, {"value", 12}}};
  tx.put(makeFunction(c, unary, Array{"field", data, "bind"}));
  tx.commit();
  Session session(store, {runner});
  auto hole = Object{{"bind", "v"}, {"type", "i64"}};
  auto match = [&](Value body) {
    return session.call("graph.find", Object{{"pattern", body}, {"verbose", true}});
  };
  auto found = match(Array{"add", hole, hole});
  EXPECT_EQ(found.at("total"), Value(1));
  auto &row = found.at("items").array().at(0);
  EXPECT_EQ(row.at("id"), Value(a.str()));
  EXPECT_EQ(row.at("bindings").at("v").at("body"), local);
  auto let = Array{"let", Object{{"any", true}}, hole};
  EXPECT_EQ(match(Array{"add", let, let}).at("total"), Value(0));
  EXPECT_EQ(match(Array{"field", data, "bind"}).at("total"), Value(1));
  EXPECT_EQ(match(12).at("total"), Value(0));
  EXPECT_EQ(match(Object{{"type", pair.value()}}).at("total"), Value(1));
  EXPECT_THROW(match(Object{{"bind", "1a"}}), Error);
  EXPECT_THROW(match(Object{{"typo", "v"}}), Error);
  EXPECT_THROW(match(Array{"call"}), Error);
  EXPECT_THROW(match(Array{"no-op", 1}), Error);
}

TEST(Structural, RankDuplicateGroupsAndMaterializeOnlyTheRequestedSample) {
  Store store(":memory:");
  auto seed = store.begin();
  Value shared = Array{"add", x, 1};
  Value other = Array{"mul", x, 2};
  seed.put(makeFunction(a, unary, Array{"add", shared, other}));
  seed.put(makeFunction(b, unary, Array{"sub", shared, other}));
  seed.put(makeFunction(c, unary, shared));
  seed.commit();
  Session session(store, {runner});
  Object query{{"mode", "duplicates"}, {"limit", 1}, {"verbose", true}};
  auto first = session.call("graph.find", query);
  EXPECT_EQ(first.at("total"), Value(2));
  EXPECT_EQ(first.at("items").array().at(0).at("count"), Value(3));
  EXPECT_EQ(first.at("items").array().at(0).at("body"), shared);
  query["offset"] = first.at("next");
  auto second = session.call("graph.find", query);
  EXPECT_EQ(second.at("items").array().at(0).at("body"), other);
  EXPECT_FALSE(second.find("next"));
}

TEST(Structural, DuplicateKeysIncludeOperandTypesAndSurviveMetadataAndIdentityEdits) {
  Store store(":memory:");
  auto tx = store.begin();
  auto body = Array{"eq", x, x};
  Signature numbers{{Type::I64}, Type::Bool}, booleans{{Type::Bool}, Type::Bool};
  tx.put(makeFunction(a, numbers, body));
  tx.put(makeFunction(b, numbers, body));
  tx.put(makeFunction(c, booleans, body));
  auto first = tx.commit();
  Session session(store, {runner});
  auto groups = session.call("graph.find", Object{{"mode", "duplicates"}});
  ASSERT_EQ(groups.at("total"), Value(1));
  auto row = groups.at("items").array().at(0);
  EXPECT_EQ(row.at("count"), Value(2));
  EXPECT_EQ(row.at("functions"), Value(2));
  auto next = store.begin();
  auto ids = expressionIDs(first.at(a));
  ids["/1"] = NodeID{};
  next.putExact(
      withExpressionIDs(makeFunction(a, numbers, body, Object{{"name", "edited"}}), ids));
  next.commit();
  auto again = session.call("graph.find", Object{{"group", row.at("group")}});
  EXPECT_EQ(again.at("total"), Value(2));
  auto extract = plan({{"action", "extract"}, {"group", row.at("group")}, {"name", "equal"}});
  auto selected = session.call("graph.refactor", extract);
  EXPECT_EQ(selected.at("change_count"), Value(3));
  auto other = session.call("graph.refactor", plan({{"action", "extract"},
                                                    {"group", row.at("group")},
                                                    {"name", "renamed"},
                                                    {"expect", 2}}));
  EXPECT_EQ(other.at("snapshot"), selected.at("snapshot"));
  EXPECT_NE(other.at("review"), selected.at("review"));
}

TEST(Structural, ReachabilityPreservesPolicySubjectsTestsAndOpaqueReferences) {
  Store store(":memory:");
  auto tx = store.begin();
  auto type = NodeID::named("layout"), data = NodeID::named("constant");
  tx.put(makeFunction(a, unary, Array{"call", b.str(), x}));
  tx.put(makeFunction(b, unary, Array{"call", a.str(), x}));
  tx.put(makeFunction(c, unary, x));
  tx.put(makeTest(NodeID::named("test"), c, Array{1}, 1));
  tx.put(makeType(type, Type::Bool));
  tx.put(makeConstant(data, Type::I64, 42));
  tx.put(Node(NodeID::named("protected"), NodeKind::Interface, Object{},
              {{type, DependencyKind::Layout}}));
  tx.commit();
  SessionOptions options{runner};
  options.access = Access::Specification;
  Session session(store, options);
  auto unused = session.call("graph.find", Object{{"mode", "unused"}});
  EXPECT_EQ(unused.at("total"), Value(3));
  EXPECT_EQ(session.call("graph.find", Object{{"mode", "unreachable"}}).at("total"),
            Value(3));
  EXPECT_EQ(session.call("graph.find", Object{{"mode", "unused"}, {"roots", Array{a.str()}}})
                .at("total"),
            Value(1));
  EXPECT_THROW(session.call("graph.refactor", plan({{"action", "prune"}})), Error);
  for (auto subject : {a, c, type}) {
    auto partial = plan({{"action", "prune"}, {"ids", Array{subject.str()}}});
    EXPECT_THROW(session.call("graph.refactor", partial), Error);
  }
  auto remove = plan({{"action", "prune"}, {"ids", Array{a.str(), b.str(), data.str()}}});
  EXPECT_EQ(session.call("graph.refactor", remove).at("change_count"), Value(3));
  options.policy = EvidencePolicy::parse(
      Object{{"format", EvidencePolicy::Format},
             {"require", Array{}},
             {"subjects", Object{{a.str(), Array{"unit_tests_passed"}}}}});
  Session protectedAPI(store, options);
  EXPECT_EQ(protectedAPI.call("graph.find", Object{{"mode", "unused"}}).at("total"),
            Value(1));
  EXPECT_THROW(protectedAPI.call("graph.refactor", remove), Error);
}

TEST(Structural, ScopeAndConflictingSelectorsFailClosed) {
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(makeFunction(a, unary, Array{"add", x, 1}));
  tx.put(makeFunction(b, unary, Array{"add", x, 1}));
  Module module;
  module.exports.emplace("api", Export{a, unary});
  tx.put(module.node(c));
  tx.commit();
  Session session(store, {runner});
  auto query = [&](Object args) { return session.call("graph.find", args); };
  EXPECT_EQ(query({{"module", c.str()}, {"operation", "add"}}).at("total"), Value(1));
  EXPECT_THROW(query({{"id", b.str()}, {"ids", Array{a.str()}}}), Error);
  EXPECT_THROW(query({{"ids", Array{a.str(), a.str()}}}), Error);
  EXPECT_THROW(query({{"expression_id", a.str()}}), Error);
  EXPECT_THROW(query({{"id", a.str()}, {"expression_id", c.str()}}), Error);
  EXPECT_THROW(query({{"mode", "unused"}, {"target", b.str()}}), Error);
  EXPECT_THROW(query({{"mode", "duplicates"}, {"min_count", 1}}), Error);
  EXPECT_THROW(query({{"mode", "impact"}}), Error);
  auto preview = session.call(
      "graph.refactor",
      plan({{"action", "replace"}, {"module", c.str()}, {"pattern", 1}, {"replacement", 2}}));
  EXPECT_EQ(preview.at("change_count"), Value(1));
  EXPECT_EQ(preview.at("affected").at("exports"), Value(1));
  EXPECT_EQ(preview.at("affected").at("counts").at("function"), Value(1));
}

TEST(Refactor, DistinguishesAffectedNamesFromUnrelatedExportsOnTheSameModule) {
  Store store(":memory:");
  auto seed = store.begin();
  seed.put(makeFunction(a, unary, x));
  seed.put(makeFunction(b, unary, x));
  Module module;
  module.exports.emplace("left", Export{a, unary});
  module.exports.emplace("right", Export{b, unary});
  seed.put(module.node(c));
  seed.commit();
  SessionOptions options{runner};
  options.access = Access::Specification;
  Session session(store, options);
  auto preview =
      session.call("graph.refactor",
                   plan({{"action", "signature"},
                         {"id", a.str()},
                         {"params", Array{0, Object{{"type", "i64"}, {"default", 7}}}}}));
  const auto &impact = preview.at("affected");
  EXPECT_EQ(impact.at("exports"), Value(1));
  EXPECT_TRUE(impact.at("public_interface_changed").boolean());
  EXPECT_NE(impact.at("public_interface"), impact.at("previous_public_interface"));
  EXPECT_EQ(impact.at("previous_public_interface"),
            session.call("graph.exports").at("public_interface"));
  for (const auto &row : impact.at("items").array())
    if (row.at("id") == c.str())
      EXPECT_EQ(row.at("exports"), Value(Array{"left"}));
}

TEST(Refactor, WrappingAnOccurrenceMovesItsIdentitiesAndPinsTheBinding) {
  Store store(":memory:");
  auto seed = store.begin();
  auto old = makeFunction(a, unary, Array{"mul", x, 2});
  seed.put(old);
  seed.commit();
  auto original = expressionIDs(old);
  Session session(store, {runner});
  auto tx = session.call("graph.begin").at("tx");
  auto request = plan({{"action", "replace"},
                       {"id", a.str()},
                       {"expression_id", original.at("").str()},
                       {"pattern", Object{{"bind", "v"}}},
                       {"replacement", Array{"add", Object{{"use", "v"}}, 1}}});
  auto preview = session.call("graph.refactor", request);
  auto approved = Object{{"tx", tx}, {"review", preview.at("review")}};
  session.call("graph.stage_review", approved);
  session.call("graph.commit", Object{{"tx", tx}});
  auto ids = expressionIDs(store.head().at(a));
  EXPECT_NE(ids.at(""), original.at(""));
  for (auto &[path, uuid] : original)
    EXPECT_EQ(ids.at("/1" + path), uuid);
  auto stale =
      plan({{"action", "replace"}, {"id", a.str()}, {"pattern", 2}, {"replacement", 3}});
  auto draft = session.call("graph.begin").at("tx");
  auto reviewed = session.call("graph.refactor", stale);
  auto edit = [&](Value body) {
    session.call("graph.mutate", Object{{"tx", draft}, {"id", a.str()}, {"body", body}});
  };
  edit(9);
  edit(store.head().at(a).payload.at("body"));
  auto current = session.call("graph.diff", Object{{"tx", draft}});
  EXPECT_EQ(current.at("snapshot"), reviewed.at("before"));
  EXPECT_EQ(current.at("total"), Value(1));
  EXPECT_THROW(session.call("graph.stage_review",
                            Object{{"tx", draft}, {"review", reviewed.at("review")}}),
               Error);
  EXPECT_EQ(session.call("graph.diff", Object{{"tx", draft}}), current);
}

TEST(Refactor, SelectionEnforcesNestedWritesAndHidesUnavailableActions) {
  Store store(":memory:");
  auto original = store.begin();
  original.put(makeFunction(a, unary, Array{"add", x, 1}));
  original.commit();
  EXPECT_THROW(ToolSelection("graph.refactor,graph.create"), Error);
  SessionOptions options{runner};
  options.access = Access::Specification;
  options.tools =
      ToolSelection("graph.refactor,graph.stage_review,graph.mutate,graph.begin,graph.query");
  Session limited(store, options);
  for (auto &tool : limited.selection().catalog()) {
    if (tool.at("name") != Value("graph.refactor"))
      continue;
    auto &schema = tool.at("inputSchema").at("properties").at("steps").at("items");
    std::set<std::string> actions;
    for (auto &choice : schema.at("oneOf").array())
      actions.insert(choice.at("properties").at("action").at("const").string());
    EXPECT_EQ(actions, (std::set<std::string>{"replace", "inline", "signature"}));
  }
  Object extract{
      {"action", "extract"}, {"id", a.str()}, {"operation", "add"}, {"name", "helper"}};
  EXPECT_THROW(limited.call("graph.refactor", plan(extract)), Error);
  EXPECT_THROW(
      limited.call("graph.refactor", plan({{"action", "prune"}, {"ids", Array{a.str()}}})),
      Error);
  auto tx = limited.call("graph.begin").at("tx");
  auto preview = limited.call(
      "graph.refactor", plan({{"action", "replace"}, {"pattern", 1}, {"replacement", 2}}));
  auto request = Object{{"tx", tx}, {"review", preview.at("review")}};
  EXPECT_TRUE(limited.call("graph.stage_review", request).at("staged").boolean());
  EXPECT_THROW(limited.call("graph.stage_review", request), Error);
  EXPECT_EQ(
      limited
          .call("graph.query", Object{{"id", a.str()}, {"tx", tx}, {"fields", Array{"body"}}})
          .at("body"),
      Value(Array{"add", x, 2}));
  EXPECT_EQ(store.head().at(a).payload.at("body"), Value(Array{"add", x, 1}));
}

TEST(Refactor, RecursionAndDepthExhaustionRemainObservable) {
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(makeFunction(a, unary, Array{"call", a.str(), x}));
  tx.put(makeFunction(b, unary, Array{"call", c.str(), x}));
  tx.put(makeFunction(c, unary, Array{"add", x, 1}));
  auto callee = b;
  for (int i = 0; i < MaxCallDepth - 2; ++i) {
    auto id = NodeID::named(std::to_string(i));
    tx.put(makeFunction(id, unary, Array{"call", callee.str(), x}));
    callee = id;
  }
  tx.commit();
  Session session(store, {runner});
  auto outline = [&](NodeID id) {
    return session.call("graph.refactor", plan({{"action", "extract"},
                                                {"id", id.str()},
                                                {"name", "helper"},
                                                {"operation", id == a ? "call" : "add"}}));
  };
  EXPECT_THROW(outline(a), Error);
  EXPECT_THROW(outline(c), Error);
  EXPECT_THROW(
      session.call("graph.refactor", plan({{"action", "inline"}, {"target", a.str()}})),
      Error);
  auto inlineTarget = plan({{"action", "inline"}, {"target", c.str()}});
  inlineTarget["verify"] = false;
  EXPECT_TRUE(session.call("graph.refactor", inlineTarget).at("ok").boolean());
  auto extend = store.begin();
  extend.put(makeFunction(NodeID::named("overflow"), unary, Array{"call", callee.str(), x}));
  extend.commit();
  EXPECT_THROW(session.call("graph.refactor", inlineTarget), Error);
}

// Regression test for E11455 / E11500: agents repeatedly guessed "query" as a
// field name for graph.find. The error message should list valid fields.
TEST(FindError, UnexpectedArgumentListsValidFields) {
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(makeFunction(a, unary, Array{"add", local, local}));
  tx.commit();
  Session session(store, {runner});
  // Pass an invalid field "query" instead of the valid "pattern".
  try {
    session.call("graph.find", Object{{"query", Array{"add", local, local}}});
    FAIL() << "Expected an error for invalid field 'query'";
  } catch (const Error &e) {
    std::string msg = e.what();
    EXPECT_NE(msg.find("unexpected argument"), std::string::npos)
        << "Error should mention 'unexpected argument': " << msg;
    EXPECT_NE(msg.find("pattern"), std::string::npos)
        << "Error should list valid field 'pattern': " << msg;
  }
}
} // namespace
} // namespace graphc::test
