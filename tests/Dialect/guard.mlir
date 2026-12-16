// RUN: %graph_opt --lower-to-llvm < %s | %filecheck %s
// RUN: %graph_opt --emit-llvm < %s | %filecheck %s --check-prefix=IR
// CHECK: llvm.func @graphc_fail
// CHECK-LABEL: llvm.func @safe
// CHECK: llvm.cond_br
// CHECK: llvm.call @graphc_fail
// CHECK: llvm.return
// IR: declare void @graphc_fail(i64, i64, i64, i64)
// IR-LABEL: define i64 @safe(
// IR: br i1
// IR: call void @graphc_fail(i64 2, i64 4822678189196919, i64 -8603657889541918977, i64 4096)
// IR: ret i64
// IR: "graphc.node"=
module {
  func.func @safe(%ok: i1, %input: i64) -> i64 {
    sem.guard %ok "assertion" "00112233-4455-4677-8899-aabbccddeeff" {site = 4096 : i64}
    return %input : i64
  }
}
