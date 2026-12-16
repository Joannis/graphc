#include "graphc/Runtime/Library.h"
#include <algorithm>
#include <gtest/gtest.h>
#include <llvm/Object/Archive.h>
#include <llvm/Support/Error.h>
#include <llvm/TargetParser/Triple.h>

namespace graphc::test {
namespace {

const auto A = NodeID::named("library/entry");
const auto B = NodeID::named("library/helper");

std::vector<CompiledUnit> compile(const Target &target) {
  Store store(":memory:");
  auto tx = store.begin();
  const Signature sig{{Type::I64}, Type::I64};
  tx.put(makeFunction(A, sig, Array{"call", B.str(), Array{"arg", 0}}));
  tx.put(makeFunction(B, sig, Array{"add", Array{"arg", 0}, 7}));
  Engine engine(store, tx.commit());
  registerCompiler(engine, target);
  return compileUnits(engine);
}

TEST(StaticLibrary, DeterministicMembersAndIndexOnEveryTarget) {
  for (const auto &name : Target::triples()) {
    auto target = Target::forTriple(name.string(), 2);
    SCOPED_TRACE(target.triple);
    auto units = compile(target);
    ASSERT_EQ(units.size(), 2u);
    auto bytes = staticLibrary(target, units);
    using llvm::object::Archive;
    auto parsed = Archive::create(llvm::MemoryBufferRef(bytes, "libgraphc.a"));
    ASSERT_TRUE(static_cast<bool>(parsed)) << llvm::toString(parsed.takeError());
    auto &archive = **parsed;
    EXPECT_TRUE(archive.hasSymbolTable());
    EXPECT_FALSE(archive.isThin());
    const bool mac = llvm::Triple(target.triple).isOSDarwin();
    // The Darwin writer uses a BSD table with aligned member data. The
    // LLVM reader classifies this ordinary (32-bit index) form as BSD.
    EXPECT_EQ(archive.kind(), mac ? Archive::K_BSD : Archive::K_GNU);

    size_t i = 0;
    auto error = llvm::Error::success();
    for (auto child : archive.children(error)) {
      ASSERT_LT(i, units.size());
      auto &unit = units[i++];
      if (mac) {
        EXPECT_EQ(child.getDataOffset() % 8, 0u);
      }
      auto filename = child.getName();
      ASSERT_TRUE(static_cast<bool>(filename)) << llvm::toString(filename.takeError());
      EXPECT_EQ(*filename, unit.id.str() + ".o");
      auto body = child.getBuffer();
      ASSERT_TRUE(static_cast<bool>(body)) << llvm::toString(body.takeError());
      EXPECT_EQ(*body, unit.object);
      for (auto sym : {symbol(unit.id), entrySymbol(unit.id)}) {
        auto matched = archive.findSym(mac ? "_" + sym : sym);
        ASSERT_TRUE(static_cast<bool>(matched)) << llvm::toString(matched.takeError());
        ASSERT_TRUE(matched->has_value()) << sym;
        EXPECT_EQ((*matched)->getChildOffset(), child.getChildOffset());
      }
    }
    ASSERT_FALSE(static_cast<bool>(error)) << llvm::toString(std::move(error));
    EXPECT_EQ(i, units.size());
    std::reverse(units.begin(), units.end());
    EXPECT_EQ(staticLibrary(target, units), bytes);
  }
}

TEST(StaticLibrary, RejectsInconsistentAndUnmaterializedInput) {
  auto target = Target::native();
  auto units = compile(target);
  ASSERT_EQ(units.size(), 2u);
  EXPECT_THROW(staticLibrary(target, {}), Error);
  for (const auto &name : Target::triples()) {
    auto other = Target::forTriple(name.string());
    if (!other.isNative()) {
      EXPECT_THROW(staticLibrary(other, units), Error);
    }
  }
  auto reject = [&](CompiledUnit bad) {
    auto copy = units;
    copy[0] = bad;
    EXPECT_THROW(staticLibrary(target, copy), Error);
  };
  reject(units.back());
  auto unit = units.front();
  reject({unit.id, unit.digest, {}, unit.size});
  reject({unit.id, unit.digest, unit.object, unit.size + 1});
  reject({unit.id, Digest{}, unit.object});
  reject({unit.id, hash("blob", "abcd"), "abcd"});
  reject({unit.id, units.back().digest, units.back().object});
  target.layout.clear();
  EXPECT_THROW(staticLibrary(target, units), Error);
}
} // namespace
} // namespace graphc::test
