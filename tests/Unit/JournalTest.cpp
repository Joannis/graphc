#include "graphc/Graph/Journal.h"
#include "../TestStore.h"
#include <gtest/gtest.h>
#include <sqlite3.h>

namespace graphc::test {
namespace {
TEST(Journal, ContentAddressedChainBindsBinaryResultAndRequest) {
  TemporaryStore first, second;
  std::string bytes("a\0\xff", 3);
  Object value{{"state", 1.25}, {"ticks", UINT64_MAX}};
  Digest head;
  {
    Journal a(first.file), b(second.file);
    EXPECT_FALSE(a.head("service"));
    auto start = a.publish("service", {}, value);
    EXPECT_THROW(a.publish("service", {}, value), Error);
    EXPECT_EQ(b.publish("service", {}, value), start);
    head = a.publish("service", start, value, "a", bytes);
    EXPECT_NE(b.publish("service", start, value, "a", "abc"), head);
    EXPECT_THROW(a.publish("service", start, value, "b"), Error);
    EXPECT_THROW(a.publish("service", head, value, "a"), Error);
    EXPECT_NE(a.publish("other", {}, value), start);
    EXPECT_FALSE(a.receipt("other", "a"));
    EXPECT_THROW(a.history("service", -1, 1), Error);
    EXPECT_THROW(a.history("service", {}, 101), Error);
    EXPECT_THROW(a.publish("service", head, std::string(1024 * 1024, 'x')), Error);
  }
  Journal restarted(first.file);
  auto read = restarted.head("service");
  ASSERT_TRUE(read);
  EXPECT_EQ(read->digest, head);
  EXPECT_EQ(read->serial, 2);
  EXPECT_EQ(read->attachment, bytes);
  EXPECT_EQ(read->payload, Value(value));
  auto history = restarted.history("service", {}, 100);
  ASSERT_EQ(history.size(), 2u);
  EXPECT_EQ(history[0].previous, history[1].digest);
  EXPECT_TRUE(history[0].attachment.empty());
  EXPECT_EQ(restarted.receipt("service", "a")->attachment, bytes);
  EXPECT_THROW(Store{first.file}, Error);
  EXPECT_THROW(Journal{":memory:"}, Error);
}

TEST(Journal, CorruptHeadersAndRolledBackHeadNeverAuthorizePublication) {
  TemporaryStore tmp;
  Digest first, last;
  {
    Journal journal(tmp.file);
    first = journal.publish("service", {}, true);
    last = journal.publish("service", first, false);
    journal.publish("other", {}, 0, "q");
  }
  sqlite3 *raw = nullptr;
  ASSERT_EQ(sqlite3_open(tmp.file.c_str(), &raw), SQLITE_OK);
  std::unique_ptr<sqlite3, decltype(&sqlite3_close_v2)> db(raw, sqlite3_close_v2);
  ASSERT_EQ(sqlite3_exec(raw,
                         "UPDATE heads SET digest=(SELECT digest FROM journal WHERE "
                         "stream='service' AND serial=1) WHERE stream='service';"
                         "UPDATE journal SET header=x'11' WHERE stream='other';",
                         nullptr, nullptr, nullptr),
            SQLITE_OK);
  Journal restart(tmp.file);
  EXPECT_THROW(restart.head("service"), Error);
  EXPECT_THROW(restart.publish("service", first, false), Error);
  EXPECT_THROW(restart.publish("service", last, true), Error);
  EXPECT_THROW(restart.receipt("other", "q"), Error);
  EXPECT_THROW(restart.history("other", {}, 1), Error);
  EXPECT_THROW(restart.head("other"), Error);
}
} // namespace
} // namespace graphc::test
