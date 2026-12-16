// RUN: not %graph_opt --emit-llvm < %s 2>&1 | %filecheck %s --check-prefix=ERROR
// ERROR: invalid expression site
module {
  func.func @bad(%ok: i1) {
    sem.guard %ok "bounds" "00112233-4455-4677-8899-aabbccddeeff" {site = 4097 : i64}
    return
  }
}
