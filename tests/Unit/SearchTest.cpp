#include "../TestStore.h"
#include "graphc/API/Session.h"
#include "graphc/Semantics/Function.h"
#include <future>
#include <gtest/gtest.h>
#include <random>
#include <sqlite3.h>

namespace graphc::test {
namespace {
NodeID key(size_t i) { return NodeID::named("search-" + std::to_string(i)); }
Node item(size_t i, const Object &metadata) {
  return Node(key(i), i % 2 ? NodeKind::Constant : NodeKind::Type, Object{{"value", i}}, {},
              metadata);
}
Snapshot seed(Store &store) {
  auto tx = store.begin();
  const std::string label = key(3).str();
  for (size_t i = 0; i < 2700; ++i) {
    Object metadata;
    switch (i % 9) {
    case 0:
      metadata["name"] = "head.λ." + std::to_string(i % 7);
      break;
    case 1:
      metadata["name"] = std::string{"a\0b", 3};
      break;
    case 2:
      metadata["name"] = "prefix:" + label;
      break;
    case 3:
      metadata["name"] = label;
      break;
    case 4:
      metadata["name"] = "";
      break;
    case 5:
      metadata["name"] = "HEAD";
      break;
    case 6:
      metadata["other"] = label;
      break;
    default:
      break;
    }
    tx.put(item(i, metadata));
  }
  return tx.commit();
}

SearchPage scan(const Bindings &bindings, std::string_view text, SearchOptions opts) {
  SearchPage expected;
  for (const auto &[id, node] : bindings) {
    if (opts.kind && node->kind != *opts.kind)
      continue;
    auto *value = node->metadata.find("name");
    bool matches = opts.mode != SearchMode::Name && id.str().starts_with(text);
    if (value && opts.mode != SearchMode::ID)
      matches |= opts.mode == SearchMode::Name
                     ? value->string() == text
                     : value->string().find(text) != std::string::npos;
    if (matches && expected.total++ >= opts.offset && expected.ids.size() < opts.limit)
      expected.ids.push_back(id);
  }
  return expected;
}

TEST(Search, PagedAndDenseAgreeWithIndependentNamesAndUUIDScan) {
  Store store(":memory:");
  auto dense = seed(store), paged = store.head();
  std::mt19937 rng(801);
  std::vector<std::string> terms{
      "",   "head", "HEAD", "head.λ.2",           "λ",
      "x9", "AA",   "a-b",  std::string(1, '\0'), std::string(80, 'a')};
  auto check = [&](std::string text, SearchMode mode) {
    SearchOptions options{mode, {}, rng() % 80, rng() % 28};
    if (rng() % 2)
      options.kind = rng() % 2 ? NodeKind::Type : NodeKind::Constant;
    auto match = scan(dense.nodes(), text, options);
    EXPECT_EQ(dense.search(text, options), match) << text;
    EXPECT_EQ(paged.search(text, options), match) << text;
  };
  for (auto &text : terms) {
    check(text, SearchMode::Text);
    check(text, SearchMode::Name);
  }
  auto id = key(3).str();
  for (size_t i = 0; i <= id.size(); ++i) {
    check(id.substr(0, i), SearchMode::ID);
    check(id.substr(0, i), SearchMode::Text);
  }
  for (auto text : {"G", "z", "a-", "012345678", "abcdefad--", "01234567-A"})
    EXPECT_THROW(paged.search(text, {SearchMode::ID}), Error);
  EXPECT_THROW(paged.search(id + "0", {SearchMode::ID}), Error);
  EXPECT_EQ(paged.search(id, {SearchMode::ID}).ids, std::vector{key(3)});
  EXPECT_EQ(paged.search(id, {SearchMode::Name}).total, 300u);
  EXPECT_EQ(paged.search(id).total, 600u); // Name + UUID matches are a set.
  EXPECT_EQ(paged.search("", {SearchMode::Name}).total, 300u);
  EXPECT_EQ(paged.search("", {SearchMode::ID, {}, SIZE_MAX, 3}).total, paged.size());
  EXPECT_EQ(paged.search("", {SearchMode::ID, {}, SIZE_MAX, 3}).ids.size(), 0u);
}

TEST(Search, ReusedPagesKeepBranchAndDraftNamesSeparate) {
  TemporaryStore tmp;
  Store store(tmp.file);
  auto seedView = seed(store);
  auto original = store.head();
  auto before = original.search("HEAD", {SearchMode::Name});
  store.branch("old", original.id());
  auto tx = store.begin();
  tx.put(item(5, Object{{"name", "replaced"}}));
  auto preview = tx.preview();
  EXPECT_EQ(preview.digest(), seedView.digest());
  EXPECT_EQ(preview.search("replaced").ids, std::vector{key(5)});
  auto fork = tx.fork();
  fork.erase(key(5));
  fork.put(item(5000, Object{{"name", "second"}}));
  auto staged = fork.preview();
  EXPECT_EQ(staged.search("replaced").total, 0u);
  EXPECT_EQ(staged.search("second").ids, std::vector{key(5000)});
  EXPECT_EQ(staged.search("HEAD").total + 1, before.total);
  EXPECT_EQ(original.search("HEAD"), before);
  EXPECT_EQ(store.head().search("replaced").total, 0u);
  tx.commit();
  Store reopened(tmp.file);
  EXPECT_EQ(reopened.head().search("replaced").ids, std::vector{key(5)});
  EXPECT_EQ(reopened.head("old").search("HEAD"), before);
  EXPECT_EQ(reopened.head("old").search("replaced").total, 0u);
}

TEST(Search, ReadsNamesConcurrentlyWithPayloadMaterialization) {
  TemporaryStore tmp;
  Store store(tmp.file);
  auto expected = seed(store).search("λ");
  auto view = store.head();
  std::vector<std::future<void>> readers;
  for (size_t i = 0; i < 5; ++i)
    readers.emplace_back(std::async(std::launch::async, [&, i] {
      for (size_t j = 0; j < 20; ++j) {
        EXPECT_EQ(view.search("λ"), expected);
        EXPECT_EQ(view.search(key(j + i).str(), {SearchMode::ID}).total, 1u);
        EXPECT_EQ(view.at(key(j + i)).payload.at("value").integer(),
                  static_cast<int64_t>(i + j));
      }
    }));
  EXPECT_EQ(view.nodes().size(), 2700u);
  for (auto &reader : readers)
    reader.get();
}

TEST(Search, SearchDoesNotMaterializeUnselectedPayloads) {
  TemporaryStore tmp;
  Store store(tmp.file);
  auto original = seed(store);
  auto digest = original.at(key(5)).revision.hex();
  sqlite3 *db = nullptr;
  ASSERT_EQ(sqlite3_open(tmp.file.c_str(), &db), SQLITE_OK);
  auto statement = "UPDATE revisions SET payload=X'00' WHERE hash='" + digest + "'";
  ASSERT_EQ(sqlite3_exec(db, statement.c_str(), nullptr, nullptr, nullptr), SQLITE_OK);
  ASSERT_EQ(sqlite3_changes(db), 1);
  sqlite3_close(db);
  Session api(store, {Runner{GRAPHC_RUNNER}});
  auto request = Object{{"text", "head.λ.2"}, {"match", "name"}, {"limit", 3}};
  auto page = api.call("graph.search", request);
  EXPECT_EQ(page.at("items").array().size(), 3u);
  EXPECT_EQ(page.at("next").integer(), 3);
  EXPECT_EQ(page.at("total").integer(),
            static_cast<int64_t>(original.search("head.λ.2").total));
  EXPECT_THROW(api.call("graph.search", Object{{"match", "id"}, {"text", key(5).str()}}),
               Error);
  EXPECT_THROW(api.call("graph.search", Object{{"match", "bad"}}), Error);
  EXPECT_THROW(api.call("graph.search", Object{{"match", "name"}}), Error);
  EXPECT_THROW(store.head().nodes(), Error);
}
} // namespace
} // namespace graphc::test
