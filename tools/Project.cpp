#include "Project.h"
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <sys/stat.h>
#include <thread>

namespace graphc {
namespace {
namespace fs = std::filesystem;

bool present(const fs::path &path) {
  return fs::symlink_status(path).type() != fs::file_type::not_found;
}

bool directory(const fs::path &path) {
  if (!present(path))
    return false;
  if (!fs::is_directory(fs::symlink_status(path)))
    throw Error("project", "expected a local project directory at " + path.string());
  return true;
}

void regular(const fs::path &path) {
  if (!Project::localFile(path))
    throw Error("project", "missing project file " + path.string());
}

// Identify a store without letting SQLite create a database, migrate a
// schema or create WAL sidecars. Store still validates it when opened.
bool graphStore(const fs::path &path) {
  std::array<char, 72> header{};
  std::ifstream input(path, std::ios::binary);
  if (!input)
    throw Error("project", "cannot inspect candidate database " + path.string());
  input.read(header.data(), header.size());
  auto bytes = std::string_view(header.data(), header.size());
  return input.gcount() == std::streamsize(header.size()) &&
         bytes.starts_with(std::string_view("SQLite format 3\0", 16)) &&
         bytes.substr(68, 4) == "GRC1";
}

void checkStore(const fs::path &db, bool existing) {
  if (present(db)) {
    // Concurrent first use can briefly expose the database before SQLite
    // commits GraphC's application id. Only retry this read-only probe.
    for (unsigned delay = 1;; delay *= 2) {
      regular(db);
      if (graphStore(db))
        break;
      if (delay > 64 ||
          (delay > 1 && fs::file_size(db) != 0 && !present(db.string() + "-journal")))
        throw Error("project", "expected a GraphC database at " + db.string() +
                                   ", use --db to override");
      std::this_thread::sleep_for(std::chrono::milliseconds(delay));
    }
  } else if (existing) {
    throw Error("project", "selected GraphC database disappeared, restart the server");
  }
  for (auto suffix : {"-wal", "-shm", "-journal"}) {
    fs::path sidecar = db.string() + suffix;
    if (Project::localFile(sidecar) && !present(db))
      throw Error("project", "database sidecar without its store, use --db");
  }
}

fs::path databaseAt(const fs::path &root) {
  auto standard = root / ".graphc" / "graph.sqlite";
  if (present(standard))
    return standard;
  fs::path match;
  for (const auto &file : fs::directory_iterator(root)) {
    auto &path = file.path();
    auto ext = path.extension();
    if (ext != ".sqlite" && ext != ".db" && ext != ".sqlite3")
      continue;
    if (!fs::is_regular_file(file.symlink_status())) {
      if (path.filename() == "graph.sqlite" || path.filename() == "graphc.sqlite")
        regular(path);
      continue;
    }
    if (!graphStore(path))
      continue;
    if (!match.empty())
      throw Error("project",
                  "multiple GraphC stores in " + root.string() + ", select one with --db");
    match = path;
  }
  return match;
}

// Legacy examples use sources.json. Recognize such common names only
// with GraphC's exact discriminator. Dedicated names fail on bad content.
fs::path packagesAt(const fs::path &root) {
  fs::path match;
  for (auto name : {".graphc/sources.json", ".graphc/packages.json", "graphc.sources.json",
                    "sources.json", "packages.json"}) {
    auto file = root / name;
    if (!present(file))
      continue;
    if (name == std::string_view("sources.json") ||
        name == std::string_view("packages.json")) {
      if (!fs::is_regular_file(fs::symlink_status(file)))
        continue;
      try {
        auto data = optionDocument(file.c_str(), "package_source");
        if (!data.find("format") || data.at("format") != packages::Sources::Format)
          continue;
      } catch (const Error &) {
        continue;
      }
    }
    regular(file);
    if (!match.empty())
      throw Error("project", "multiple source configurations in " + root.string() +
                                 ", select one with --packages");
    match = file;
  }
  if (match.empty() && Project::localFile(root / "graphc.workspace.json") &&
      directory(root / ".graphc" / "workspace")) {
    auto selection = root / ".graphc" / "workspace" / "sources.json";
    if (Project::localFile(selection))
      match = selection;
  }
  if (match.empty() && Project::localFile(root / "graphc.app.json") &&
      directory(root / ".graphc" / "app")) {
    auto selection = root / ".graphc" / "app" / "sources.json";
    if (Project::localFile(selection))
      match = selection;
  }
  return match;
}

bool boundary(const fs::path &dir) {
  if (dir == dir.root_path() || dir == fs::weakly_canonical("/tmp") ||
      dir == fs::weakly_canonical(fs::temp_directory_path()))
    return true;
  auto *home = std::getenv("HOME");
  return home && *home && dir == fs::weakly_canonical(home);
}
} // namespace

std::shared_ptr<const packages::Sources> Project::sources() const {
  auto data = optionDocument(packages.c_str(), "package_source");
  const auto &base = packages.parent_path();
  Array entries;
  for (auto &item : data.at("sources").array()) {
    const auto &name = item.at("directory").string();
    if (name.empty() || name.find('\0') != name.npos || name.find("://") != name.npos)
      throw Error("project", "expected a local package directory");
    auto path = fs::canonical(base / name);
    auto relative = path.lexically_relative(root);
    if (relative.empty() || *relative.begin() == "..")
      throw Error("project", "an external catalog requires explicit --packages");
    auto entry = item.object();
    entry["directory"] = path.string();
    entries.emplace_back(std::move(entry));
  }
  auto config = data.object();
  config["sources"] = std::move(entries);
  return std::make_shared<packages::Sources>(packages::Sources::open(config, base));
}

void Project::ignoreLocalFiles() const {
  auto file = root / ".graphc" / ".gitignore";
  // A second launcher may have created it. Never alter user-owned rules.
  auto closeFile = [](std::FILE *stream) { std::fclose(stream); };
  std::unique_ptr<std::FILE, decltype(closeFile)> stream(std::fopen(file.c_str(), "wx"),
                                                         closeFile);
  if (!stream && errno == EEXIST)
    return;
  if (!stream || std::fputs("/graph.sqlite*\n/catalog/\n/sources.json\n", stream.get()) < 0 ||
      std::fflush(stream.get()))
    throw Error("project", "cannot write project .gitignore");
}

bool Project::localFile(const fs::path &path) {
  // SQLite creates and removes journal files while other clients open
  // the store. Read type and link count together without following links.
  struct stat info{};
  if (::lstat(path.c_str(), &info) == 0) {
    // Darwin can return the inode being unlinked with zero remaining
    // names between lookup and stat. It is already gone from the directory.
    if (S_ISREG(info.st_mode) && info.st_nlink <= 1)
      return info.st_nlink == 1;
  } else if (errno == ENOENT) {
    return false;
  }
  throw Error("project", "expected a regular project file without links at " + path.string());
}

bool Project::localDirectory(const fs::path &path) { return directory(path); }

Project Project::discover(const ProjectOptions &config) {
  if (!config.database.empty()) {
    if (!config.project.empty())
      throw Error("usage", "select --db or --project");
    auto db = fs::absolute(config.database);
    return {db.parent_path(), config.database, config.packages, false,
            fs::exists(config.database)};
  }
  bool pinned = !config.project.empty();
  auto start = fs::canonical(pinned ? config.project : fs::current_path());
  if (!fs::is_directory(start))
    throw Error("project", "--project expects a directory");
  Project result{start, {}, config.packages, true};
  for (auto dir = start;; dir = dir.parent_path()) {
    if (dir != start && boundary(dir))
      break;
    bool marker = directory(dir / ".graphc") || localFile(dir / "graphc.workspace.json") ||
                  localFile(dir / "graphc.app.json");
    auto database = databaseAt(dir);
    auto sources = config.packages.empty() ? packagesAt(dir) : fs::path{};
    if (marker || !database.empty() || !sources.empty() || present(dir / ".git") || pinned) {
      result.root = dir;
      result.database = std::move(database);
      if (config.packages.empty())
        result.packages = std::move(sources);
      break;
    }
    if (boundary(dir))
      break;
  }
  result.existing = !result.database.empty();
  if (!result.existing)
    result.database = result.root / ".graphc" / "graph.sqlite";
  checkStore(result.database, result.existing);
  return result;
}

Value Project::description() const {
  return Object{
      {"root", root.string()},
      {"database", fs::absolute(database).string()},
      {"packages", packages.empty() ? Value{} : Value(fs::absolute(packages).string())},
      {"discovered", inferred},
      {"existing", existing}};
}

void Project::configure(SessionOptions &options, const ProjectOptions &settings) const {
  if (inferred) {
    options.workspace = PackageWorkspace{root, root / ".graphc" / "workspace"};
    options.application.emplace();
    options.application->database = database;
    // An operator may supply an application catalog once in the launcher
    // environment. Never read a registry or another project from the manifest.
    if (!options.sources && settings.packages.empty() &&
        (packages.empty() || packages == root / ".graphc" / "app" / "sources.json")) {
      if (auto *catalog = std::getenv("GRAPHC_PACKAGES"); catalog && *catalog)
        options.sources = std::make_shared<packages::Sources>(packages::Sources::open(
            optionDocument(catalog, "package_source"), fs::path(catalog).parent_path()));
    }
  }
  if (!options.sources && !packages.empty())
    options.sources = sources();
}

std::unique_ptr<Store> Project::open() const try {
  if (inferred) {
    auto parent = database.parent_path();
    if (parent != root && !directory(parent)) {
      if (existing)
        throw Error("project", "selected project directory disappeared");
      fs::create_directory(parent);
      (void)directory(parent);
    }
    checkStore(database, existing);
    if (!existing && parent != root)
      ignoreLocalFiles();
  }
  return std::make_unique<Store>(database.string());
} catch (const fs::filesystem_error &e) {
  throw Error("project", e.what());
}
} // namespace graphc
