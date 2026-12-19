#include "../../lib/Verification/Device.h"
#include "graphc/Lowering/Compiler.h"
#include "graphc/Runtime/WebAssembly.h"
#include <gtest/gtest.h>

namespace graphc::test {
namespace {
using detail::device::evaluateGPU;
using detail::device::evaluateShader;
using detail::symbolic::Inputs;

std::string change(std::string text, std::string_view before, std::string_view after) {
  auto i = text.find(before);
  EXPECT_NE(i, std::string::npos);
  return text.replace(i, before.size(), after);
}

TEST(Translation, IndependentlyChecksDeviceProgramsAndRejectsCrossRowAccess) {
  auto id = NodeID::named("validate.device");
  Signature sig{{Type::I32, Type::I32}, Type::I32};
  Store store(":memory:");
  auto tx = store.begin();
  tx.put(makeFunction(id, sig, Array{"add", Array{"arg", 0}, Array{"arg", 1}}));
  Engine compiler(store, tx.preview());
  registerCompiler(compiler, Target::native());
  Inputs frame(sig);
  auto sum = z3::sext((frame.args[0] + frame.args[1]).extract(31, 0), 32);
  auto mismatch = [&](const detail::symbolic::LLVMResult &actual) {
    z3::solver solver(frame.z);
    solver.add(frame.valid && (sum != actual.output));
    return solver.check();
  };
  auto module = compiler.run("gpu_mlir", id).bytes;
  auto gpu = [&](const std::string &text) { return evaluateGPU(frame, sig, id, text); };
  EXPECT_EQ(mismatch(gpu(module)), z3::unsat);
  EXPECT_EQ(mismatch(gpu(change(module, "arith.addi", "arith.subi"))), z3::sat);
  EXPECT_THROW(gpu(change(module, "global_id  x", "global_id  y")), Error);
  EXPECT_THROW(gpu(change(module, "graphc_map", "other")), Error);
  EXPECT_THROW(gpu(change(module, "%arg2[", "%arg1[")), Error);
  EXPECT_THROW(gpu(change(module, "output_words = 1", "output_words = 2")), Error);
  EXPECT_THROW(gpu(change(module, " : i32\n      memref.store",
                          " overflow<nsw> : i32\n      memref.store")),
               Error);
  EXPECT_THROW(gpu(change(module, "memref.store", "gpu.barrier\n      memref.store")), Error);
  EXPECT_THROW(gpu(module.substr(0, module.size() / 2)), Error);
  for (bool web : {false, true}) {
    auto code = compiler.run(web ? "wgsl" : "metal", id).bytes;
    auto read = [&](std::string_view text) { return evaluateShader(frame, sig, text, web); };
    EXPECT_EQ(mismatch(read(code)), z3::unsat);
    EXPECT_EQ(mismatch(read(change(code, " + ", " - "))), z3::sat);
    EXPECT_EQ(mismatch(read(change(code, "buffer1[lane]", "buffer0[lane]"))), z3::sat);
    for (size_t n = 0; n < code.size(); ++n)
      EXPECT_THROW(read(std::string_view(code).substr(0, n)), Error);
    EXPECT_THROW(read(code + "more"), Error);
    for (auto invalid : {"buffer2[0u]", "buffer2[1u]", "buffer2[v0]", "buffer0[lane]",
                         "buffer2[4294967296u]", "buffer2[v09]"})
      EXPECT_THROW(read(change(code, "buffer2[lane]", invalid)), Error);
    EXPECT_THROW(read(change(code, "buffer0[lane]", "buffer2[lane]")), Error);
    auto write = "  buffer2[lane] = v2;\n";
    EXPECT_THROW(read(change(code, write, "")), Error);
    EXPECT_THROW(read(change(code, write, std::string(write) + write)), Error);
    EXPECT_THROW(read(change(code, "v2 = ", "v0 = ")), Error);
    EXPECT_THROW(read(change(code, "v0 + v1", "lane * 4294967295u")), Error);
    if (web) {
      EXPECT_THROW(read(change(code, "/ 1u", "/ 2u")), Error);
      EXPECT_THROW(read(change(code, "@binding(1)", "@binding(0)")), Error);
      EXPECT_THROW(read(change(code, "lane >=", "lane >")), Error);
    } else {
      EXPECT_THROW(read(change(code, "buffer(1)", "buffer(0)")), Error);
      EXPECT_THROW(read(change(code, "const uint", "uint")), Error);
    }
  }
  EXPECT_EQ(compiler.events("jit_link"), 0u);
}

TEST(Translation, PublicationChecksActualShaderSource) {
  auto id = NodeID::named("validated.browser");
  std::string wasm = "wasm", source = "reviewed";
  auto shader = hash("blob", source);
  BrowserReview review{true, {{id, hash("blob", wasm)}}, {{id, shader}}};
  BrowserModule module{wasm,
                       {{"format", "graphc.webgpu/1"},
                        {"entry", id.str()},
                        {"kernel", shader.hex()},
                        {"shader", source}},
                       {{id, {0, wasm.size()}}}};
  EXPECT_NO_THROW(review.check(module));
  module.manifest["shader"] = "changed";
  EXPECT_THROW(review.check(module), Error);
  module.manifest["kernel"] = hash("blob", "changed").hex();
  EXPECT_THROW(review.check(module), Error);
}
} // namespace
} // namespace graphc::test
