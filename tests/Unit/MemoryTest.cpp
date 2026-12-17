#include "../../lib/Runtime/Memory.h"
#include "../../tools/graph-runner/Transfers.h"
#include "graphc/Lowering/GuardCodes.h"
#include "graphc/Semantics/Type.h"
#include <array>
#include <cstdlib>
#include <gtest/gtest.h>
#include <map>
#include <random>

// The unit tests call the recoverable C API directly, never generated code.
extern "C" [[noreturn]] void graphc_fail(int64_t, uint64_t, uint64_t, uint64_t) {
  std::abort();
}

namespace {
using namespace graphc;
static_assert(guardCode("allocation") == GC_ALLOCATION);
static_assert(guardCode("invalid_owner") == GC_INVALID_OWNER);
static_assert(guardCode("missing_key") == GC_MISSING_KEY);
static_assert(guardCode("bounds") == GC_BOUNDS);
static_assert(guardCode("unicode") == GC_UNICODE);
static_assert(guardCode("byte_range") == GC_BYTE_RANGE);
static_assert(guardCode("output_limit") == GC_OUTPUT_LIMIT);
static_assert(MaxInputBytes == GC_MAX_IO_BYTES && MaxOutputBytes == GC_MAX_IO_BYTES);
static_assert(MaxMemoryBytes == GC_MAX_BYTES && DefaultMemoryBytes == GC_DEFAULT_BYTES);

const auto bytes = gc_format(GC_BYTES, 1, 0);
const auto text = gc_format(GC_TEXT, 1, 0);
const auto table = gc_format(GC_MAP, 2, 1);

struct Arena : testing::Test {
  std::array<uint8_t, 32769> storage{};
  GCMemory m{};
  std::array<uint64_t, GC_FRAME_WORDS> frame{};
  void SetUp() override {
    ASSERT_EQ(
        0, graphc_init(&m, storage.data(), storage.size(), nullptr, 0, nullptr, 0, nullptr));
  }
  int dispatch(unsigned op, std::initializer_list<uint64_t> args) {
    frame.fill(0);
    std::copy(args.begin(), args.end(), frame.begin());
    return graphc_dispatch(&m, op, frame.data());
  }
  uint64_t call(unsigned op, std::initializer_list<uint64_t> args) {
    EXPECT_EQ(0, dispatch(op, args)) << "command " << op;
    return frame[0];
  }
};

TEST_F(Arena, InitializationRejectsAliasedOrOversizedHostSpansBeforeWriting) {
  auto *data = storage.data();
  uint64_t written = 17;
  EXPECT_EQ(GC_INVALID_OWNER,
            graphc_init(&m, data, 128, data + 127, 2, nullptr, 0, &written));
  EXPECT_EQ(GC_INVALID_OWNER, graphc_init(&m, data + 4, 8, nullptr, 0, data, 5, &written));
  EXPECT_EQ(GC_INVALID_OWNER, graphc_init(&m, nullptr, 0, data, 50, data + 40, 20, &written));
  EXPECT_EQ(GC_INVALID_OWNER, graphc_init(&m, data, 64, nullptr, 0, nullptr, 0, &m.peak));
  EXPECT_EQ(GC_INVALID_OWNER,
            graphc_init(&m, data, GC_MAX_BYTES + 1, nullptr, 0, nullptr, 0, nullptr));
  EXPECT_EQ(GC_INVALID_OWNER,
            graphc_init(&m, nullptr, 0, data, MaxInputBytes + 1, nullptr, 0, nullptr));
  EXPECT_EQ(GC_INVALID_OWNER,
            graphc_init(&m, nullptr, 0, nullptr, 0, data, MaxOutputBytes + 1, &written));
  EXPECT_EQ(m.budget, storage.size());
  EXPECT_EQ(written, 17u);
  EXPECT_EQ(0, graphc_init(&m, data, 128, data + 128, 16, data + 144, 16, &written));
  EXPECT_EQ(written, 0u);
  EXPECT_EQ(0, graphc_init(&m, nullptr, 0, nullptr, 0, nullptr, 0, nullptr));
  EXPECT_EQ(graphc_used(&m), 0u);
}

TEST_F(Arena, WorkerRejectsInvalidTransferPlansBeforeCallingGeneratedCode) {
  Array cases{Array{0, 0, 0, 0}};
  Object first{{"mode", "view"}, {"slot", 0}, {"format", text}};
  Object second{{"mode", "move"}, {"slot", 3}, {"format", bytes}};
  Object plan{{"budget", 128},
              {"params", Array{first, second}},
              {"result", bytes},
              {"lengths", Array{Array{4, 1}}}};
  worker::Transfers transfer(plan, cases, 4, 1);
  EXPECT_EQ(transfer.bytes, 5u);
  int64_t args[4]{};
  const uint8_t input[]{0, 0, 0, 65, 123};
  ASSERT_EQ(0, transfer.import(m, 0, input, args));
  EXPECT_NE(args[0], args[3]);
  EXPECT_EQ(args[1], 0);
  EXPECT_EQ(args[2], 1);
  EXPECT_EQ(123, call(GC_AT, {bytes, static_cast<uint64_t>(args[3]), 0, UINT64_MAX, 0}));
  EXPECT_EQ(GC_INVALID_OWNER, transfer.finish(m, args)); // second owner left live
  EXPECT_EQ(0, graphc_release(&m, args[3]));
  EXPECT_EQ(0, graphc_used(&m));
  EXPECT_THROW(worker::Transfers(plan, cases, 4, 2), Error);
  EXPECT_THROW(worker::Transfers(plan, Array{Array{-1, 0, 0, 0}}, 4, 1), Error);
  EXPECT_THROW(worker::Transfers(plan, Array{Array{0, 0, 0, 7}}, 4, 1), Error);
  EXPECT_THROW(worker::Transfers(plan, cases, 3, 1), Error);
  for (auto [field, value] : Object{{"budget", MaxMemoryBytes + 1},
                                    {"result", UINT64_MAX},
                                    {"lengths", Array{Array{3, 1}}},
                                    {"unknown", 0}}) {
    auto changed = plan;
    changed[field] = value;
    EXPECT_THROW(worker::Transfers(changed, cases, 4, 1), Error);
  }
  for (auto [field, value] :
       Object{{"mode", "address"}, {"slot", 2}, {"format", gc_format(GC_SET, 2, 1)}}) {
    auto changed = plan;
    auto bad = second;
    bad[field] = value;
    changed["params"] = Array{first, bad};
    EXPECT_THROW(worker::Transfers(changed, cases, 4, 1), Error);
  }
  plan["lengths"] = Array{Array{MaxCollectionBytes, 1}};
  EXPECT_THROW(worker::Transfers(plan, cases, 4, 1), Error);
}

TEST_F(Arena, AccountingAndAtomicGrowth) {
  ASSERT_EQ(0, graphc_init(&m, storage.data(), 51, nullptr, 0, nullptr, 0, nullptr));
  EXPECT_EQ(0, call(GC_TRY_ALLOC, {bytes, UINT64_MAX}));
  EXPECT_EQ(0, call(GC_USED, {}));
  auto a = call(GC_ALLOC, {bytes, 0});
  EXPECT_EQ(48, graphc_used(&m));
  for (int i = 0; i < 3; ++i)
    EXPECT_EQ(1, call(GC_TRY_PUSH, {bytes, a, 0, UINT64_MAX, 42}));
  EXPECT_EQ(0, call(GC_TRY_PUSH, {bytes, a, 0, UINT64_MAX, 43}));
  EXPECT_EQ(0, call(GC_TRY_RESERVE, {bytes, a, 0, UINT64_MAX, UINT64_MAX}));
  EXPECT_EQ(GC_ALLOCATION, dispatch(GC_PUSH, {bytes, a, 0, UINT64_MAX, 44}));
  EXPECT_EQ(3, call(GC_LENGTH, {bytes, a, 0, UINT64_MAX}));
  EXPECT_EQ(42, call(GC_AT, {bytes, a, 0, UINT64_MAX, 2}));
  EXPECT_EQ(51, call(GC_USED, {}));
  EXPECT_EQ(0, graphc_release(&m, a));
  EXPECT_EQ(0, graphc_used(&m));
  EXPECT_EQ(51, call(GC_PEAK, {}));
  EXPECT_NE(a, call(GC_ALLOC, {bytes, 3}));
  EXPECT_EQ(GC_INVALID_OWNER, graphc_release(&m, a));
  EXPECT_EQ(GC_INVALID_OWNER, dispatch(GC_LENGTH, {bytes, a, 0, UINT64_MAX}));
  EXPECT_EQ(2, m.allocations);
}

TEST_F(Arena, ViewsSurviveCompactionAndRejectForgery) {
  auto a = call(GC_ALLOC, {bytes, 0});
  uint8_t input[] = {7, 8, 9};
  uint64_t b;
  ASSERT_EQ(0, graphc_import(&m, bytes, input, sizeof input, &b));
  auto used = graphc_used(&m);
  EXPECT_EQ(b, call(GC_SLICE, {bytes, b, 0, UINT64_MAX, 1, 2}));
  EXPECT_EQ(used, graphc_used(&m));
  EXPECT_EQ(2, call(GC_EXTEND, {bytes, a, 0, UINT64_MAX, b, 1, 2}));
  EXPECT_EQ(8, call(GC_AT, {bytes, a, 0, UINT64_MAX, 0}));
  EXPECT_EQ(9, call(GC_AT, {bytes, a, 0, UINT64_MAX, 1}));
  EXPECT_EQ(0, graphc_release(&m, a));
  EXPECT_EQ(9, call(GC_AT, {bytes, b, 1, 2, 1}));
  EXPECT_EQ(GC_INVALID_OWNER, dispatch(GC_PUSH, {bytes, b, 1, 2, 4}));
  EXPECT_EQ(GC_INVALID_OWNER, dispatch(GC_DROP, {bytes, b, 0, 3}));
  EXPECT_EQ(GC_INVALID_OWNER, dispatch(GC_BORROW, {text, b, 0, 3}));
  EXPECT_EQ(GC_INVALID_OWNER, dispatch(GC_ALLOC, {gc_format(GC_MAP, 2, 2), 1}));
  EXPECT_EQ(GC_INVALID_OWNER, dispatch(GC_DROP, {bytes, UINT64_MAX, 0, UINT64_MAX}));
  EXPECT_EQ(GC_BOUNDS, dispatch(GC_SLICE, {bytes, b, 1, 2, 1, UINT64_MAX}));
  EXPECT_EQ(GC_BOUNDS, dispatch(GC_AT, {bytes, b, UINT64_MAX, 2, 0}));
  EXPECT_EQ(GC_BOUNDS, dispatch(GC_AT, {bytes, b, 1, 2, 2}));
  EXPECT_EQ(GC_BYTE_RANGE, dispatch(GC_PUSH, {bytes, b, 0, UINT64_MAX, 256}));
  EXPECT_EQ(0, graphc_release(&m, b));
  EXPECT_EQ(0, graphc_used(&m));
}

TEST_F(Arena, HashTablesMatchReferenceAfterDeletesAndRehashes) {
  auto a = call(GC_ALLOC, {table, 1});
  std::map<uint64_t, uint64_t> values;
  std::mt19937_64 random(45212);
  for (unsigned i = 1; i <= 20000; ++i) {
    auto key = random() % 301;
    if (random() % 3) {
      auto value = random();
      auto inserted = values.insert_or_assign(key, value).second;
      ASSERT_EQ(inserted, call(GC_INSERT, {table, a, 0, UINT64_MAX, key, value}));
    } else {
      ASSERT_EQ(values.erase(key), call(GC_REMOVE, {table, a, 0, UINT64_MAX, key}));
    }
    ASSERT_EQ(values.contains(key), call(GC_CONTAINS, {table, a, 0, UINT64_MAX, key}));
    ASSERT_EQ(values.contains(key) ? values.at(key) : 17,
              call(GC_GET_OR, {table, a, 0, UINT64_MAX, key, 17}));
    if (i % 500 == 0) {
      ASSERT_EQ(values.size(), call(GC_SORT, {table, a, 0, UINT64_MAX, 0, GC_UNSIGNED}));
      size_t index = 0;
      for (auto [k, v] : values) {
        ASSERT_EQ(k, call(GC_AT, {table, a, 0, UINT64_MAX, index++}));
        ASSERT_EQ(v, frame[1]);
        ASSERT_EQ(v, call(GC_GET, {table, a, 0, UINT64_MAX, k}));
      }
    }
  }
  EXPECT_EQ(0, call(GC_CLEAR, {table, a, 0, UINT64_MAX}));
  EXPECT_EQ(GC_MISSING_KEY, dispatch(GC_GET, {table, a, 0, UINT64_MAX, 1}));
}

TEST_F(Arena, ImportAndExportCanonicalBytes) {
  std::array<uint8_t, 32> data{};
  uint64_t ticket = 0, size = 0;
  EXPECT_EQ(GC_INVALID_OWNER, graphc_import(&m, table, data.data(), 17, &ticket));
  EXPECT_EQ(GC_INVALID_OWNER, graphc_import(&m, table, data.data(), 32, &ticket));
  EXPECT_EQ(0, graphc_used(&m));
  data[2] = 0xd8;
  EXPECT_EQ(GC_UNICODE, graphc_import(&m, text, data.data(), 4, &ticket));
  EXPECT_EQ(0, graphc_used(&m));
  data[31] = 5;
  ASSERT_EQ(0, graphc_import(&m, table, data.data(), data.size(), &ticket));
  EXPECT_EQ(5, call(GC_GET, {table, ticket, 0, UINT64_MAX, 0}));
  EXPECT_EQ(GC_OUTPUT_LIMIT, graphc_export(&m, table, ticket, nullptr, 0, &size));
  EXPECT_EQ(32, size);
  std::array<uint8_t, 32> copy{};
  EXPECT_EQ(0, graphc_export(&m, table, ticket, copy.data(), copy.size(), &size));
  EXPECT_EQ(data, copy);
}
} // namespace
