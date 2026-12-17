#include <graphc/API/JSON.h>
#include <graphc/Verification/Equivalence.h>
#include <graphc/Verification/Verification.h>
#include <iostream>

int main(int argc, char **argv) {
  using namespace graphc;
  if (argc != 2) {
    std::cerr << "usage: increment DB\n";
    return 1;
  }
  try {
    Store store(argv[1]);
    const auto id = NodeID::named("example.increment");
    auto tx = store.begin();
    const bool create = tx.base().nodes().empty();
    if (create) {
      tx.put(makeFunction(id, {{Type::I64}, Type::I64}, Array{"add", Array{"arg", 0}, 1}));
      tx.put(makeTest(NodeID::named("example.increment.test"), id, {41}, 42));
    }
    Runner runner{GRAPHC_RUNNER};
    Engine engine(store, tx.preview());
    registerVerification(engine, Target::native(), runner);
    auto report = verify(engine, Policy::Tested);
    if (!report.ok()) {
      std::cerr << json(report.value(engine)) << '\n';
      return 2;
    }
    auto answer = runner.execute(engine, id, {41});
    // Check an alternative implementation without publishing it.
    auto alternative = tx.fork();
    alternative.put(
        makeFunction(id, {{Type::I64}, Type::I64}, Array{"sub", Array{"arg", 0}, -1}));
    EquivalenceChecker checker(store, tx.preview(), alternative.preview());
    auto proof = checker.compare(id, id);
    if (!proof.proven()) {
      std::cerr << json(proof.value()) << '\n';
      return 2;
    }
    if (create)
      tx.commit();
    std::cout << json(Object{{"result", answer},
                             {"stats", statistics(engine)},
                             {"equivalence", proof.value()},
                             {"proof_stats", checker.statistics()}})
              << '\n';
    return 0;
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
