#include <gtest/gtest.h>
#include <llvm/Support/BLAKE3.h>
#include <mlir/IR/MLIRContext.h>
#include <sqlite3.h>

TEST(Toolchain, LinkedDependencies) {
  mlir::MLIRContext context(mlir::MLIRContext::Threading::DISABLED);
  EXPECT_NE(context.getLoadedDialect("builtin"), nullptr);
  EXPECT_EQ(llvm::BLAKE3().final()[0], 0xaf);
  EXPECT_GE(sqlite3_libversion_number(), 3037000);
}
