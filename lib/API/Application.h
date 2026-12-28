#pragma once
#include "SourceBuild.h"
#include "WorkspaceFiles.h"

namespace graphc::api::app {
using namespace workspace_graph;
inline constexpr std::string_view Descriptor = "graphc.app.json";
inline constexpr std::string_view Pins = "graphc.lock";
inline constexpr std::string_view State = ".graphc/app/state.json";
inline constexpr std::string_view Catalog = ".graphc/app/sources.json";

struct Source {
  packages::Manifest manifest;
  std::string entry;
  bool service;
  Object imports;
  std::optional<std::string> transport;
  Documents documents;
  Value policy{};
  static Source load(Files &);
  NodeID stage(Transaction &, const packages::Installation &);
};

Value scaffold(Files &, const Value &);
Array taskExample();
Value startEvent();
Object execute(Engine &, const SessionOptions &, const Value &, NodeID, bool service,
               const Runner::ObjectPins *, std::map<Digest, Output> &);
struct Reproduction {
  Digest sources;
  const Value *expected;
};
Object build(Engine &, const SessionOptions &, const packages::Lockfile &, NodeID,
             bool service, const std::optional<std::string> &transport,
             const fs::path &directory, const Runner::ObjectPins *, const Value *policy,
             const Reproduction *, std::optional<Digest> cachePins);
} // namespace graphc::api::app
