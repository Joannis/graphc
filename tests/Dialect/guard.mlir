// CHECK: llvm.func @graphc_fail
// CHECK-LABEL: llvm.func @safe
// CHECK: llvm.cond_br
// CHECK: llvm.call @graphc_fail
// CHECK: llvm.return
module {
  func.func @safe(%ok: i1, %input: i64) -> i64 {
    sem.guard %ok "assertion" "00112233-4455-4677-8899-aabbccddeeff"
    return %input : i64
  }
}
