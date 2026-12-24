// DO NOT MERGE. Replays only synthetic fixture captures on the same runner.
// Output numeric timings and solver statuses, never the query or model.
#include <z3++.h>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <stdexcept>

using Clock = std::chrono::steady_clock;
static void limits(z3::solver &s, unsigned ms, unsigned rlimit) {
  s.set("timeout", ms); s.set("rlimit", rlimit); s.set("random_seed", 0u);
}
static long long elapsed(Clock::time_point begin) {
  return std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-begin).count();
}
static z3::expr read(z3::context &ctx, const std::string &path) {
  z3::solver parser(ctx);
  parser.from_file(path.c_str());
  auto a=parser.assertions();
  if (a.size()!=1) throw std::runtime_error("unexpected assertion count");
  return a[0];
}
static void run(const std::string &query, unsigned ms, unsigned rlimit, bool simplify) {
  z3::context ctx;
  auto original=read(ctx,query);
  auto started=Clock::now();
  auto candidate=simplify ? original.simplify() : original;
  auto simplify_us=elapsed(started);
  z3::solver s(ctx); limits(s,ms,rlimit); s.add(candidate);
  auto solve_start=Clock::now();
  auto status=s.check();
  auto solve_us=elapsed(solve_start);
  std::cout << (simplify ? " simplified=" : " original=") << status
    << " rewrite_us=" << simplify_us << " solve_us=" << solve_us;
}
int main(int argc, char **argv) {
  if (argc!=2) return 2;
  unsigned captured=0;
  for (unsigned i=0;i<8;++i) {
    auto dir=std::filesystem::path(argv[1])/std::to_string(i);
    if (!std::filesystem::exists(dir)) continue;
    try {
      std::string stage; unsigned ms=0,rlimit=0;
      std::ifstream meta(dir/"limits.txt");
      if (!(meta>>stage>>ms>>rlimit) || (stage!="object" && stage!="llvm_ir") ||
          !ms || ms>25 || !rlimit || rlimit>50000) throw std::runtime_error("invalid metadata");
      auto query=(dir/"query.smt2").string();
      if (std::filesystem::file_size(query)>256*1024) throw std::runtime_error("too large");
      ++captured;
      z3::context ctx;
      auto original=read(ctx,query), rewritten=original.simplify();
      z3::solver eq(ctx); limits(eq,ms,rlimit); eq.add(original != rewritten);
      auto start=Clock::now(); auto equivalent=eq.check(); auto eq_us=elapsed(start);
      std::cout << "capture=" << i << " stage=" << stage << " bytes="
        << std::filesystem::file_size(query) << " timeout_ms=" << ms << " rlimit=" << rlimit
        << " equivalent_xor=" << equivalent << " equivalence_us=" << eq_us << '\n';
      // Alternating order across a fixed three paired repetitions, fresh contexts.
      for(unsigned pair=0;pair<3;++pair) {
        std::cout << "pair=" << pair;
        run(query,ms,rlimit,pair%2!=0); run(query,ms,rlimit,pair%2==0);
        std::cout << '\n';
      }
    } catch(...) {
      std::cout << "capture=" << i << " unavailable\n";
    }
  }
  std::cout << "captures_read=" << captured << '\n';
}
