#include "../../lib/Verification/Analysis.h"
#include "../../lib/Verification/WasmProgram.h"
#include "graphc/Runtime/WebAssembly.h"
#include <gtest/gtest.h>

namespace graphc::test {
namespace {
TEST(Translation, ChecksLinkedWebAssemblyAndRejectsBrokenBinaries) {
  for (auto opt : {0, 2}) {
    auto subject = NodeID::named("wasm.validation");
    Store store(":memory:");
    auto tx = store.begin();
    tx.put(makeFunction(subject, {{Type::I64, Type::I64}, Type::I64},
                        Array{"add", Array{"arg", 0}, Array{"arg", 1}}));
    auto target = Target::native(opt);
    Engine compiler(store, tx.preview());
    registerCompiler(compiler, target);
    auto module = linkWebAssembly(compiler, subject);
    auto &bytes = module.bytes;
    EXPECT_NO_THROW(detail::wasm::parse(bytes));
    for (size_t j = 0; j < bytes.size(); ++j)
      EXPECT_THROW(detail::wasm::parse(std::string_view(bytes).substr(0, j)), Error);

    // Check exactly the same graph, bridge and wasm_object results each
    // time. Substitute a downstream module without ever running its bytes.
    auto validate = [&](const std::string &candidate) {
      Engine engine(store, tx.preview());
      registerCompiler(engine, target);
      engine.define("wasm_link", "test_wasm", hash("blob", candidate).hex(),
                    [&](Context &, NodeID, const Value &) { return candidate; });
      detail::registerTranslation(engine, target, {});
      auto proof = engine.run("validate_translation", subject, Object{{"stage", "wasm"}});
      EXPECT_EQ(engine.events("jit_link"), 0u);
      return decode(proof.bytes);
    };
    auto good = validate(bytes);
    EXPECT_EQ(good.at("status"), Value("proven"));
    EXPECT_TRUE(good.at("linked_module_checked").boolean());
    EXPECT_EQ(good.at("linked_module"), Value(hash("blob", bytes).hex()));
    BrowserReview review{true, {{subject, hash("blob", bytes)}}};
    EXPECT_NO_THROW(review.check(module));
    BrowserReview missing{true};
    EXPECT_THROW(missing.check(module), Error);

    auto changed = bytes;
    auto at = bytes.find("\x20\x01\x20\x02\x7c");
    ASSERT_NE(at, std::string::npos);
    changed[at + 4] = 0x7d; // i64.add to i64.sub
    auto bad = validate(changed);
    EXPECT_EQ(bad.at("status"), Value("disproven"));
    EXPECT_EQ(bad.at("counterexample").at("args"), Value(Array{0, 1}));
    auto replaced = module;
    replaced.bytes = changed;
    EXPECT_THROW(review.check(replaced), Error);

    changed[at + 4] = 0x6a; // i32.add would consume the wrong operand types.
    EXPECT_EQ(validate(changed).at("status"), Value("unsupported"));
    changed = bytes;
    auto label = bytes.find("graphc_status");
    ASSERT_NE(label, std::string::npos);
    changed[label] = 'x';
    EXPECT_EQ(validate(changed).at("status"), Value("unsupported"));
    changed = bytes;
    changed.replace(9, 1, "\x80\x80\x80\x80\x10");
    EXPECT_EQ(validate(changed).at("status"), Value("unsupported"));
    EXPECT_EQ(validate(bytes + "extra").at("status"), Value("unsupported"));
  }
}
} // namespace
} // namespace graphc::test
