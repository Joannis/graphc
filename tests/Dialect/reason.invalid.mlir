// RUN: not %graph_opt --emit-llvm < %s 2>&1 | %filecheck %s --check-prefix=ERROR
// ERROR: unknown guard reason
module {
  func.func @bad(%ok: i1) {
    sem.guard %ok "bogus" "00112233-4455-4677-8899-aabbccddeeff"
    return
  }
}
