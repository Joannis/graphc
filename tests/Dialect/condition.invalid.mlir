// RUN: not %graph_opt --emit-llvm < %s 2>&1 | %filecheck %s --check-prefix=ERROR
// ERROR: expects different type than prior uses: 'i1' vs 'i64'
module {
  func.func @bad(%ok: i64) {
    sem.guard %ok "assertion" "00112233-4455-4677-8899-aabbccddeeff"
    return
  }
}
