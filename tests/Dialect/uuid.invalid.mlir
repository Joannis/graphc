// RUN: not %graph_opt --emit-llvm < %s 2>&1 | %filecheck %s --check-prefix=ERROR
// ERROR: canonical graph node UUID
module {
  func.func @bad(%ok: i1) {
    sem.guard %ok "assertion" "bad"
    return
  }
}
