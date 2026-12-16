#include "Build.h"
#include "../Options.h"
#include "graphc/API/JSON.h"
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/raw_ostream.h>

namespace graphc {
namespace {
struct BuildOptions {
  std::optional<NodeID> root;
  std::optional<std::filesystem::path> output;
  std::string branch = "main";
  bool check = false;
  bool verbose = false;

  SessionOptions parse(int argc, char **argv) {
    std::vector<char *> common{argv[0]};
    for (int i = 3; i < argc; ++i) {
      std::string_view flag(argv[i]);
      if (flag == "--root" && i + 1 < argc && !root)
        root = NodeID::parse(argv[++i]);
      else if (flag == "--branch" && i + 1 < argc)
        branch = argv[++i];
      else if (flag == "--out" && i + 1 < argc && !output)
        output = argv[++i];
      else {
        check |= flag == "--policy";
        common.push_back(argv[i]);
      }
    }
    return launchOptions(static_cast<int>(common.size()), common.data(), 1, &verbose);
  }
};

Digest objectSet(const Target &target, const std::vector<CompiledUnit> &units) {
  auto contents = encode(Array{1, target.identity()});
  for (const auto &unit : units) {
    contents.append(reinterpret_cast<const char *>(unit.id.bytes.data()),
                    unit.id.bytes.size());
    contents.append(reinterpret_cast<const char *>(unit.digest.bytes.data()),
                    unit.digest.bytes.size());
  }
  return hash("object-set", contents);
}

void emit(const std::filesystem::path &directory, const std::vector<CompiledUnit> &units,
          const Snapshot &snapshot, const Target &target, Digest digest) {
  std::error_code ec;
  if (!std::filesystem::create_directory(directory, ec))
    throw Error("file", ec ? ec.message() : "output directory already exists");
  std::string manifest = json(Object{{"format", 1},
                                     {"kind", "graphc-object-set"},
                                     {"digest", digest.hex()},
                                     {"target", target.identity()},
                                     {"units", units.size()}}) +
                         "\n";
  for (const auto &unit : units) {
    auto filename = unit.id.str() + ".o";
    writeExclusive(directory / filename, unit.object);
    manifest += json(Object{{"id", unit.id.str()},
                            {"file", filename},
                            {"interface", snapshot.at(unit.id).payload.at("interface")},
                            {"entry", entrySymbol(unit.id)},
                            {"symbol", symbol(unit.id)},
                            {"object", unit.digest.hex()},
                            {"size", unit.object.size()}}) +
                "\n";
  }
  // An interrupted export does not have a complete manifest.
  writeExclusive(directory / "manifest.jsonl", manifest);
}
} // namespace

void writeExclusive(const std::filesystem::path &path, std::string_view bytes) {
  std::error_code ec;
  llvm::raw_fd_ostream out(path.string(), ec, llvm::sys::fs::CD_CreateNew);
  if (ec)
    throw Error("file", "cannot create output: " + ec.message());
  out.write(bytes.data(), bytes.size());
  out.close();
  if (out.has_error()) {
    out.clear_error();
    throw Error("file", "cannot write output");
  }
}

Value buildCommand(int argc, char **argv) {
  BuildOptions build;
  auto options = build.parse(argc, argv);
  if (!std::filesystem::is_regular_file(argv[2]))
    throw Error("database", "building requires an existing store");
  Store store(argv[2]);
  Engine engine(store, store.head(build.branch), options.cache);
  registerVerification(engine, options.target, options.runner, options.solver);
  std::map<NodeID, Digest> checked;
  if (build.check) {
    auto report = verify(engine, options.policy, options.jobs);
    if (!report.ok())
      return report.value(engine, build.verbose);
    for (const auto &entry : report.artifacts)
      checked.emplace(NodeID::parse(entry.at("subject").string()),
                      Digest::parse(entry.at("object").string()));
  }
  auto units = compileUnits(engine, build.root, options.jobs);
  if (units.empty())
    throw Error("empty", "no functions to build");
  if (build.check && options.policy == Policy::Release)
    for (auto &unit : units)
      if (!checked.contains(unit.id) || checked.at(unit.id) != unit.digest)
        throw Error("nonreproducible", "object differs from release evidence", unit.id.str());
  auto digest = objectSet(options.target, units);
  if (build.output)
    emit(*build.output, units, engine.view(), options.target, digest);
  Object result{{"ok", true},
                {"units", units.size()},
                {"artifact", digest.hex()},
                {"target", options.target.triple},
                {"snapshot", engine.view().digest().hex()},
                {"materialized", build.output.has_value()},
                {"stats", statistics(engine, build.verbose)}};
  if (build.check)
    result["verified_policy"] = name(options.policy);
  return result;
}
} // namespace graphc
