#include "graphc/Graph/Archive.h"
#include "../TestStore.h"
#include <algorithm>
#include <fstream>
#include <gtest/gtest.h>

namespace graphc::test {
namespace {
using Path = std::filesystem::path;
const auto A = NodeID::named("archive-A"), B = NodeID::named("archive-B");

std::string bytes(const Path &path) {
  std::ifstream input(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(input), {});
}
Snapshot pair(Store &store, bool reversed = false, std::string comment = "fixture") {
  auto tx = store.begin();
  for (auto id : reversed ? std::array{A, B} : std::array{B, A}) {
    tx.put(Node(id, NodeKind::Type, Object{{"interface", "recursive"}},
                {{id == A ? B : A, DependencyKind::Layout}},
                Object{{"provenance", comment}, {"note", std::string("a\0b", 3)}}));
  }
  return tx.commit();
}

TEST(Archive, DeterministicAcrossStoresPreservesCyclesAndSeparatesMetadata) {
  TemporaryStore tmp;
  Store source(tmp.file), other(":memory:"), receiver(":memory:");
  auto empty = writeArchive(other.head(), tmp.dir / "empty");
  EXPECT_EQ(empty.hex(), "98e33cc1d157aa43f9e69f9ebc52321302cc8014a548f3e4a2506b0bd5f07cba");
  auto original = pair(source);
  auto first = tmp.dir / "first";
  auto digest = writeArchive(original, first);
  EXPECT_EQ(digest, writeArchive(pair(other, true), tmp.dir / "second"));
  EXPECT_EQ(bytes(first), bytes(tmp.dir / "second"));
  auto renamed = pair(other, true, "different");
  EXPECT_EQ(renamed.digest(), original.digest());
  EXPECT_NE(digest, writeArchive(renamed, tmp.dir / "metadata"));
  EXPECT_THROW(writeArchive(renamed, first), Error);
  EXPECT_THROW(readArchive(receiver, first, empty), Error);
  auto imported = readArchive(receiver, first, digest);
  auto draft = imported.draft.preview();
  EXPECT_TRUE(receiver.head().nodes().empty());
  EXPECT_EQ(draft.resolved(), original.resolved());
  EXPECT_EQ(draft.at(A).metadata, original.at(A).metadata);
  EXPECT_EQ(imported.draft.commit().digest(), original.digest());
  EXPECT_THROW(readArchive(receiver, first), Error);
  EXPECT_EQ(receiver.history().size(), 2u);
  EXPECT_EQ(digest, writeArchive(receiver.head(), tmp.dir / "reexport"));
}

TEST(Archive, ConcurrentHeadChangeRejectsPublication) {
  TemporaryStore tmp;
  Store producer(":memory:"), store(tmp.file), concurrent(tmp.file);
  auto file = tmp.dir / "program";
  writeArchive(pair(producer), file);
  auto result = readArchive(store, file);
  auto edit = concurrent.begin();
  edit.put(Node(A, NodeKind::Constant, Object{{"value", 3}}));
  auto published = edit.commit();
  EXPECT_THROW(result.draft.commit(), Error);
  EXPECT_EQ(store.head().digest(), published.digest());
  EXPECT_EQ(store.head().nodes().size(), 1u);
}

TEST(Archive, RejectsMalformedAndInconsistentRecordsEvenWithARecomputedChecksum) {
  TemporaryStore tmp;
  Store source(":memory:"), receiver(":memory:");
  auto file = tmp.dir / "valid", bad = tmp.dir / "bad";
  auto snapshot = pair(source);
  writeArchive(snapshot, file);
  auto full = bytes(file);
  auto reject = [&](std::string value, bool rehash = false) {
    if (rehash) {
      auto digest =
          hash("snapshot-file", std::string_view(value).substr(0, value.size() - 32));
      std::copy(digest.bytes.begin(), digest.bytes.end(), value.end() - 32);
    }
    std::ofstream(bad, std::ios::binary).write(value.data(), value.size());
    EXPECT_THROW(readArchive(receiver, bad), Error);
    EXPECT_EQ(receiver.head().id(), 1);
  };
  for (size_t n = 0; n < full.size(); ++n)
    reject(full.substr(0, n));
  reject(full + "X");
  auto corrupt = [&](size_t offset, bool rehash) {
    auto modified = full;
    modified.at(offset) ^= 0x7f;
    reject(modified, rehash);
  };
  corrupt(3, true);  // version
  corrupt(4, true);  // oversized node count
  corrupt(8, true);  // claimed snapshot
  corrupt(56, true); // frame size
  corrupt(60, true); // node encoding
  corrupt(full.size() - 1, false);
  auto &first = *snapshot.nodes().begin()->second;
  size_t second = 40 + 16 + 8 + first.canonical().size() + encode(first.metadata).size();
  auto duplicate = full;
  std::copy_n(duplicate.begin() + 40, 16, duplicate.begin() + second);
  reject(duplicate, true);
  auto dangling = full.substr(0, second) + std::string(32, '\0');
  dangling[7] = 1;
  reject(dangling, true);
  std::filesystem::create_symlink(file, tmp.dir / "link");
  EXPECT_THROW(readArchive(receiver, tmp.dir / "link"), Error);
  EXPECT_THROW(readArchive(receiver, tmp.dir), Error);
}
} // namespace
} // namespace graphc::test
