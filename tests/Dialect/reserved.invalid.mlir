// RUN: not %graph_opt --emit-llvm < %s 2>&1 | %filecheck %s --check-prefix=ERROR
// ERROR: graphc_fail is a reserved symbol
module {
  func.func private @graphc_fail()
  func.func @bad(%ok: i1) {
    sem.guard %ok "assertion" "00112233-4455-4677-8899-aabbccddeeff"
    return
  }
}
