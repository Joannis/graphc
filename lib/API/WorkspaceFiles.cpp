#include "WorkspaceFiles.h"
#include "../Packages/Files.h"
#include "Internal.h"
#include "graphc/API/JSON.h"
#include <algorithm>
#include <fcntl.h>
#include <llvm/ADT/ArrayRef.h>
#include <llvm/Support/SHA256.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace graphc::api::workspace_graph {
namespace {
using namespace packages;
using internal::readFile;
using internal::replaceFile;
constexpr size_t MaxFile = 1024 * 1024;

Manifest manifest(const std::string &name, std::string version,
                  const Value &dependencies = Object{}) {
  return Manifest::parse(Object{{"format", Manifest::Format},
                                {"name", name},
                                {"version", std::move(version)},
                                {"dependencies", dependencies}});
}

void directory(const fs::path &path, bool create = false) {
  if (create && !fs::exists(fs::symlink_status(path)))
    fs::create_directory(path);
  if (!fs::is_directory(fs::symlink_status(path)))
    throw Error("workspace",
                "expected a local directory without links: " + path.filename().string());
}

void regularOrAbsent(const fs::path &path) {
  struct stat st{};
  if (::lstat(path.c_str(), &st) == 0) {
    if (S_ISREG(st.st_mode) && st.st_nlink == 1)
      return;
  } else if (errno == ENOENT)
    return;
  throw Error("workspace", "expected a private regular file: " + path.filename().string());
}

Value adapter(const Manifest &m, const Value &recipe, std::string_view source) {
  const auto &contract = m.native.isNull() ? m.transport : m.native;
  if (contract.isNull() || recipe.object().size() != 6 ||
      recipe.at("format") != PackageWorkspace::AdapterFormat ||
      recipe.at("language") != "c11" || recipe.at("source") != "adapter.c" ||
      !Type::validLabel(recipe.at("id").string()) ||
      recipe.at("libraries").array().size() > 16)
    throw Error("adapter", "expected graphc.adapter/1 for a native or transport member");
  std::set<std::string> names;
  for (const auto &item : recipe.at("libraries").array()) {
    auto &name = item.string();
    if ((!Type::validLabel(name) && name != "c++" && name != "stdc++") ||
        !names.insert(name).second)
      throw Error("adapter", "invalid or duplicate system library name");
  }
  auto digest = Digest::parse(recipe.at("sha256").string());
  if (source.empty() || llvm::SHA256::hash({reinterpret_cast<const uint8_t *>(source.data()),
                                            source.size()}) != digest.bytes)
    throw Error("adapter_digest",
                "adapter source differs from its reviewed declaration: " + m.name);
  return recipe;
}

std::string serialized(const Value &value) {
  auto bytes = json(value) + "\n";
  if (bytes.size() > MaxFile)
    throw Error("limit", "workspace document exceeds 1 MiB");
  return bytes;
}

// The launcher may reach its build directory through several absolute paths
// (e.g. /tmp and /private/tmp). Prove that the selected catalog is ours, then
// open it through the checked build path, never a path taken from the file.
Value managedCatalog(const fs::path &output, const Value &config) {
  const auto &entries = config.at("sources").array();
  if (entries.size() != 1)
    throw Error("workspace", "unmanaged sources.json in build directory");
  const auto &entry = entries.front();
  const auto &path = entry.at("directory").string();
  Index index{Digest::parse(entry.at("index").string()), 0};
  auto dir = fs::canonical(output / "catalog");
  std::error_code error;
  if (path.find('\0') != path.npos || !fs::path(path).is_absolute() ||
      config != index.config(path) || fs::canonical(path, error) != dir || error)
    throw Error("workspace", "unexpected workspace catalog path");
  return index.config(dir);
}
} // namespace

Project Project::parse(const Value &v) {
  if (v.at("format") != PackageWorkspace::Format || v.object().size() != 6)
    throw Error(
        "workspace",
        "expected graphc.workspace/1 with name, version, members, dependencies and standard");
  Project result{
      manifest(v.at("name").string(), v.at("version").string(), v.at("dependencies")),
      {},
      v.at("standard").boolean()};
  for (const auto &item : v.at("members").array()) {
    const auto &name = item.string();
    (void)manifest(name, "0.0.0");
    if (name == Descriptor || name == Pins || name == "graph.sqlite" ||
        name == "graphc.sqlite" || name == "graphc.sources.json" ||
        name == result.root.name || result.root.dependencies.contains(name) ||
        !result.members.insert(name).second || (result.standard && name.starts_with("std.")))
      throw Error("workspace", "duplicate, reserved or ambiguous member " + name);
  }
  if (result.members.empty() || result.members.size() + result.root.dependencies.size() > 64)
    throw Error(
        "workspace",
        "expected at least one member and up to 64 direct dependencies including members");
  return result;
}

Value Project::value() const {
  auto result = root.value().object();
  result["format"] = PackageWorkspace::Format;
  result["members"] = Array(members.begin(), members.end());
  result["standard"] = standard;
  return result;
}

Files::Lock::Lock(const fs::path &path) {
  directory(path);
  fd = ::open(path.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
  if (fd < 0 || ::flock(fd, LOCK_EX | LOCK_NB)) {
    if (fd >= 0)
      ::close(fd);
    throw Error("conflict",
                "cannot lock package workspace, retry when the current build finishes");
  }
}

Files::Lock::~Lock() { ::close(fd); }

Files::Files(const PackageWorkspace &paths)
    : root(paths.root), output(paths.output), sourceLock(root) {}

const std::optional<std::string> &Files::read(const fs::path &relative) {
  auto [it, added] = inputs.try_emplace(relative);
  if (added) {
    auto path = root / relative;
    regularOrAbsent(path);
    it->second = readFile(path, std::min(remaining, MaxFile));
    if (it->second)
      remaining -= it->second->size();
  }
  return it->second;
}

std::optional<Value> Files::document(const fs::path &relative) {
  const auto &bytes = read(relative);
  if (!bytes)
    return {};
  try {
    return parseJSON(*bytes);
  } catch (const Error &e) {
    throw Error(e.code, relative.string() + ": " + e.what());
  }
}

void Files::change(const fs::path &relative, Value data) {
  auto bytes = serialized(data);
  if (read(relative) != bytes)
    edits[relative] = std::move(bytes);
}

Digest Files::identity() const {
  Object data;
  for (auto &[name, bytes] : inputs)
    data.emplace(name.string(),
                 bytes ? Value(hash("workspace-file/1", *bytes).hex()) : Value{});
  return hash("workspace-inputs/1", encode(data));
}

void Files::validate() const {
  for (auto &[relative, bytes] : inputs) {
    if (relative.has_parent_path())
      directory(root / relative.parent_path());
    regularOrAbsent(root / relative);
    if (readFile(root / relative, MaxFile) != bytes)
      throw Error("conflict", "workspace input changed: " + relative.string());
  }
}

void Files::finish(const std::optional<Value> &config, const std::function<void()> &commit) {
  if (config && commit)
    throw Error("workspace", "use one final selection operation");
  validate();
  // Only replace an index selection managed by this output directory.
  std::optional<std::string> previous;
  auto path = output / "sources.json";
  if (config) {
    regularOrAbsent(path);
    previous = readFile(path, MaxFile);
    if (previous)
      (void)managedCatalog(output, parseJSON(*previous));
  }
  std::vector<fs::path> written;
  try {
    for (auto &[relative, bytes] : edits) {
      replaceFile(root / relative, inputs.at(relative), bytes);
      written.push_back(relative);
    }
    if (config && previous != serialized(*config))
      replaceFile(path, previous, serialized(*config));
    if (commit)
      commit();
  } catch (...) {
    for (auto it = written.rbegin(); it != written.rend(); ++it) {
      auto file = root / *it;
      if (readFile(file, MaxFile) != edits.at(*it))
        continue;
      if (auto &old = inputs.at(*it))
        replaceFile(file, edits.at(*it), *old);
      else
        fs::remove(file);
    }
    throw;
  }
}

Value Files::initialize(const std::string &name, const std::string &version) {
  auto member = manifest(name, version);
  auto key = name + ".identity";
  std::replace(key.begin(), key.end(), '-', '_');
  if (!validCapability(key))
    throw Error("workspace", "member name cannot form a qualified capability");
  member.module = NodeID::random();
  auto previous = document(Descriptor);
  auto project = previous ? Project::parse(*previous)
                          : Project{manifest("local.packages", "1.0.0"), {}, true};
  if (!project.members.insert(name).second)
    throw Error("exists", "workspace member already exists");
  project = Project::parse(project.value());
  auto dir = root / name;
  if (!fs::create_directory(dir))
    throw Error("exists", "member directory already exists");
  try {
    for (auto &[file, data] : scaffold(member))
      change(fs::path(name) / file, std::move(data));
    change(Descriptor, project.value());
    finish();
  } catch (...) {
    std::error_code ignored;
    fs::remove(dir, ignored);
    throw;
  }
  return Object{{"ok", true},
                {"member", name},
                {"manifest", member.value()},
                {"workspace", Descriptor},
                {"members", project.members.size()}};
}

Member Files::load(const std::string &name) {
  directory(root / name);
  Documents files;
  for (auto file : {"package.json", "graph.json", "contracts.json", "tests.json",
                    "exports.json", "adapter.json"}) {
    auto path = fs::path(name) / file;
    if (auto doc = document(path))
      files.emplace(file, std::move(*doc));
    else if (std::string_view(file) != "contracts.json" &&
             std::string_view(file) != "adapter.json")
      throw Error("workspace", "missing " + path.string());
  }
  auto m = Manifest::parse(files.at("package.json"));
  if (m.name != name)
    throw Error("workspace", "member name differs from directory " + name);
  auto member = prepare(m, files);
  if (auto it = files.find("adapter.json"); it != files.end()) {
    auto &source = read(fs::path(name) / "adapter.c");
    if (!source)
      throw Error("adapter", "missing adapter.c for " + name);
    member.adapter = adapter(m, it->second, *source);
  }
  return member;
}

std::string_view Files::adapterSource(const Member &member) {
  if (member.adapter.isNull())
    throw Error("adapter", "member has no declared adapter");
  return *inputs.at(fs::path(member.manifest.name) / "adapter.c");
}

void Files::prepareOutput() {
  directory(output.parent_path(), true);
  directory(output, true);
  if (fs::equivalent(output, root) || fs::exists(output / Descriptor) ||
      fs::exists(output / "package.json") ||
      (fs::exists(root / ".graphc") && fs::equivalent(output, root / ".graphc")))
    throw Error("workspace",
                "use a dedicated build directory outside source and project files");
  // Distinct workspaces may share an operator-selected output directory.
  // Never switch its catalog concurrently or ignore preexisting user files.
  outputLock.emplace(output);
  if (fs::is_empty(output))
    replaceFile(output / ".gitignore", {}, "*\n");
  directory(output / "catalog", true);
}

static void checkDatabase(const fs::path &db) {
  regularOrAbsent(db);
  for (auto suffix : {"-wal", "-shm", "-journal"}) {
    auto file = db.string() + suffix;
    regularOrAbsent(file);
    if (fs::exists(file) && !fs::exists(db))
      throw Error("workspace", "verification cache sidecar without its store");
  }
}

std::unique_ptr<Store> Files::applicationStore(const fs::path &database) {
  if (database != root / ".graphc" / "graph.sqlite" || output != root / ".graphc" / "app")
    throw Error("project", "an application requires its own default project store");
  prepareOutput();
  auto ignore = database.parent_path() / ".gitignore";
  if (!fs::exists(fs::symlink_status(ignore)))
    replaceFile(ignore, {}, "/graph.sqlite*\n/app/\n/catalog/\n/sources.json\n");
  checkDatabase(database);
  return std::make_unique<Store>(database.string());
}

std::unique_ptr<Store> Files::cache(CacheMode mode) {
  prepareOutput();
  if (mode != CacheMode::Persistent)
    return std::make_unique<Store>(":memory:");
  auto db = output / "verification.sqlite";
  checkDatabase(db);
  auto store = std::make_unique<Store>(db.string());
  if (store->head().size())
    throw Error("workspace", "workspace cache contains a project graph");
  return store;
}

void Files::audit(const Lockfile &lock) const {
  regularOrAbsent(output / "sources.json");
  auto raw = readFile(output / "sources.json", MaxFile);
  if (!raw)
    throw Error("workspace", "missing workspace catalog, run package build");
  auto sources = Sources::open(managedCatalog(output, parseJSON(*raw)));
  if (sources.catalog().size() != lock.packages.size())
    throw Error("lockfile", "catalog size differs from workspace lock");
  for (auto &item : sources.catalog()) {
    auto it = lock.packages.find(item.manifest.name);
    if (it == lock.packages.end() || it->second.value() != item.value())
      throw Error("lockfile", "catalog release differs from workspace lock");
    (void)sources.read(item.digest);
  }
}
} // namespace graphc::api::workspace_graph
