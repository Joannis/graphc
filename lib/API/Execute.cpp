#include "Internal.h"
#include "graphc/Runtime/Fixture.h"
#include "graphc/Runtime/Protocol.h"

namespace graphc {
Value Session::execute(const Value &args) {
  outputs.clear();
  auto runner = options.runner;
  if (auto *budget = args.find("memory_bytes")) {
    auto amount = budget->unsignedInteger();
    if (amount > runner.memoryBytes)
      throw Error("limit", "memory_bytes exceeds the session budget");
    runner.memoryBytes = amount;
  }
  Engine engine(store, view(args), options.cache);
  registerVerification(engine, options.target, runner, options.solver);
  auto subject = api::selectedFunction(engine, args);
  auto *inputs = args.find("inputs");
  if (bool(args.find("args")) == bool(inputs))
    throw Error("arguments", "supply exactly one of args or inputs", subject.str());
  Object result{{"id", subject.str()}};
  std::optional<Input> supplied;
  const Input *input = nullptr;
  if (auto *data = args.find("input")) {
    if (auto ref = FixtureRef::parse(*data))
      supplied.emplace(ref->read(engine));
    else
      supplied = Input::parse(*data);
    input = &*supplied;
    result["input"] = input->identity();
  } else if (auto *digest = args.find("input_digest")) {
    const auto &stored = requireInput(*digest);
    input = &stored.snapshot;
    result["input"] = stored.identity;
  }

  std::vector<Runner::Row> cases;
  if (inputs) {
    const auto &rows = inputs->array();
    if (rows.empty() || rows.size() > protocol::MaxCases)
      throw Error("limit", "expected 1..256 input arrays", subject.str());
    cases.reserve(rows.size());
    for (const auto &row : rows)
      cases.emplace_back(row.array());
  } else {
    cases.emplace_back(args.at("args").array());
  }

  std::vector<std::string> captured;
  bool live = api::flag(args, "live");
  if (live && !options.grants)
    throw Error("capability_denied", "this session has no live grants", subject.str());
  Value recording;
  ExternalCalls calls{live ? &*options.grants : nullptr, args.find("replay"), &recording};
  std::vector<MemoryReport> memory;
  auto values = runner.executeRows(engine, subject, cases, nullptr, input, &captured, nullptr,
                                   calls, &memory);
  if (!memory.empty()) {
    if (inputs) {
      Array reports;
      for (const auto &report : memory)
        reports.emplace_back(report.value());
      result["memory"] = std::move(reports);
    } else {
      result["memory"] = memory.front().value();
    }
  }
  calls.describe(result);
  engine.event("jit_link");
  if (inputs)
    result["results"] = std::move(values);
  else
    result["result"] = std::move(values.front());

  if (!captured.empty()) {
    // Limit the initial payload across the entire batch. The caller can
    // fetch a full window from any selected row without another JIT link.
    Array pages;
    for (auto &bytes : captured) {
      Output output(std::move(bytes));
      auto digest = output.digest();
      auto stored = outputs.try_emplace(digest, std::move(output));
      pages.push_back(stored.first->second.page(0, 4096 / captured.size()));
    }
    if (inputs)
      result["outputs"] = std::move(pages);
    else
      result["output"] = std::move(pages.front());
  }
  result["stats"] = statistics(engine, api::flag(args, "verbose"));
  return result;
}
} // namespace graphc
