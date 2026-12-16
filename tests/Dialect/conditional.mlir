// RUN: %graph_opt --lower-to-llvm < %s | %filecheck %s
// RUN: %graph_opt --emit-llvm < %s | %filecheck %s --check-prefix=IR
// CHECK-COUNT-1: llvm.func @graphc_fail
// CHECK-LABEL: llvm.func @choose
// CHECK: llvm.cond_br
// CHECK: llvm.call @graphc_fail
// CHECK: llvm.call @graphc_fail
// CHECK: llvm.return
// IR-LABEL: define i64 @choose(
// IR: br i1
// IR: call void @graphc_fail(i64 1, i64 0, i64 17, i64 0)
// IR: call void @graphc_fail(i64 3, i64 0, i64 34, i64 0)
// IR: phi i64
// IR: ret i64
module {
  func.func @choose(%take: i1, %safe: i1, %depth: i1, %input: i64) -> i64 {
    %result = scf.if %take -> (i64) {
      sem.guard %safe "division" "00000000-0000-0000-0000-000000000011"
      scf.yield %input : i64
    } else {
      sem.guard %depth "depth" "00000000-0000-0000-0000-000000000022"
      %one = arith.constant 1 : i64
      %other = arith.addi %input, %one : i64
      scf.yield %other : i64
    }
    return %result : i64
  }
}
