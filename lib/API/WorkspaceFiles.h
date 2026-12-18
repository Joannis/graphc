#pragma once

#include "WorkspaceGraph.h"
#include "graphc/API/Session.h"
#include "graphc/Packages/Sources.h"

namespace graphc::api::workspace_graph {
namespace fs = std::filesystem;
inline constexpr std::string_view Descriptor = "graphc.workspace.json";
inline constexpr std::string_view Pins = "graphc.workspace.lock";

struct Project {
  packages::Manifest root;
  std::set<std::string, std::less<>> members;
  bool standard = false;
  static Project parse(const Value &);
  Value value() const;
};

// Bound to launcher-owned locations. Names used as directory components
// have already passed the package name parser. Retain the read set until
// the review and publication decisions have both been checked.
class Files {
public:
  explicit Files(const PackageWorkspace &);
  Files(const Files &) = delete;
  const fs::path root, output;
  std::optional<Value> document(const fs::path &relative);
  void change(const fs::path &relative, Value data);
  void finish(const std::optional<Value> &config = {},
              const std::function<void()> &commit = {});
  void validate() const;
  Value initialize(const std::string &name, const std::string &version);
  Member load(const std::string &name);
  std::string_view adapterSource(const Member &);
  Digest identity() const;
  std::unique_ptr<Store> cache(CacheMode mode);
  std::unique_ptr<Store> applicationStore(const fs::path &database);
  void audit(const packages::Lockfile &) const;

private:
  std::map<fs::path, std::optional<std::string>> inputs;
  std::map<fs::path, std::string> edits;
  size_t remaining = packages::MaxInstallationBytes;
  struct Lock {
    explicit Lock(const fs::path &);
    Lock(const Lock &) = delete;
    ~Lock();
    int fd;
  };
  Lock sourceLock;
  std::optional<Lock> outputLock;
  void prepareOutput();
  const std::optional<std::string> &read(const fs::path &relative);
};
} // namespace graphc::api::workspace_graph
