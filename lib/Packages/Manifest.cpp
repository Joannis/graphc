#include "graphc/Packages/Manifest.h"
#include "graphc/Packages/Native.h"
#include <algorithm>
#include <charconv>
#include <set>
#include <tuple>

namespace graphc::packages {
namespace {
bool digit(char c) { return '0' <= c && c <= '9'; }
bool lower(char c) { return 'a' <= c && c <= 'z'; }
bool numeric(std::string_view s) {
  return !s.empty() && std::all_of(s.begin(), s.end(), digit);
}

std::string_view pop(std::string_view &s, char ch) {
  size_t end = s.find(ch);
  auto token = s.substr(0, end);
  s = end == s.npos ? std::string_view() : s.substr(end + 1);
  return token;
}

uint32_t number(std::string_view text) {
  uint32_t result;
  if (!numeric(text) || (text.size() > 1 && text.front() == '0') ||
      std::from_chars(text.data(), text.data() + text.size(), result).ec != std::errc{})
    throw Error("version", "expected a decimal version component without leading zeros");
  return result;
}

void identifiers(std::string_view list, bool prerelease) {
  if (list.empty() || list.back() == '.')
    throw Error("version", "empty version identifier");
  while (!list.empty()) {
    auto part = pop(list, '.');
    if (part.empty() ||
        (prerelease && numeric(part) && part.size() > 1 && part.front() == '0') ||
        !std::all_of(part.begin(), part.end(), [](char c) {
          return digit(c) || lower(c) || ('A' <= c && c <= 'Z') || c == '-';
        }))
      throw Error("version", "invalid version identifier");
  }
}

void packageName(std::string_view name) {
  bool start = true;
  if (name.empty() || name.size() > 96)
    throw Error("manifest", "package names must contain 1..96 bytes");
  for (char c : name) {
    if (start ? !lower(c) : !(lower(c) || digit(c) || c == '-' || c == '.'))
      throw Error("manifest", "invalid package name");
    start = c == '.';
  }
  if (start)
    throw Error("manifest", "empty package name component");
}

bool sameCore(const Version &a, const Version &b) {
  return a.major == b.major && a.minor == b.minor && a.patch == b.patch;
}
} // namespace

Version Version::parse(std::string_view text) {
  if (text.empty() || text.size() > 128)
    throw Error("version", "expected a version of at most 128 bytes");
  Version result;
  if (auto pos = text.find('+'); pos != text.npos) {
    result.build = text.substr(pos + 1);
    identifiers(result.build, false);
    text = text.substr(0, pos);
  }
  if (auto pos = text.find('-'); pos != text.npos) {
    result.prerelease = text.substr(pos + 1);
    identifiers(result.prerelease, true);
    text = text.substr(0, pos);
  }
  result.major = number(pop(text, '.'));
  result.minor = number(pop(text, '.'));
  result.patch = number(text);
  return result;
}

std::string Version::str() const {
  auto result =
      std::to_string(major) + "." + std::to_string(minor) + "." + std::to_string(patch);
  if (!prerelease.empty())
    result += "-" + prerelease;
  if (!build.empty())
    result += "+" + build;
  return result;
}

std::strong_ordering Version::precedence(const Version &other) const {
  if (auto order =
          std::tie(major, minor, patch) <=> std::tie(other.major, other.minor, other.patch);
      order != 0)
    return order;
  std::string_view a = prerelease, b = other.prerelease;
  if (a.empty() || b.empty())
    return a.empty() <=> b.empty();
  while (!a.empty() && !b.empty()) {
    auto left = pop(a, '.'), right = pop(b, '.');
    if (left == right)
      continue;
    if (numeric(left) != numeric(right))
      return numeric(right) <=> numeric(left);
    // Prerelease numbers can be larger than machine integers.
    if (numeric(left) && left.size() != right.size())
      return left.size() <=> right.size();
    return left <=> right;
  }
  return b.empty() <=> a.empty();
}

Range Range::parse(std::string_view text) {
  if (text.empty() || text.size() > 256 || text.back() == ' ')
    throw Error("version_range", "expected a nonempty version range of at most 256 bytes");
  Range result;
  result.expression = text;
  result.alternatives.emplace_back();
  while (!text.empty()) {
    auto token = pop(text, ' ');
    if (token == "||" && !result.alternatives.back().empty() && !text.empty()) {
      result.alternatives.emplace_back();
      continue;
    }
    if (token == "*") {
      result.alternatives.back().push_back({"*", {}});
      continue;
    }
    auto end = token.find_first_not_of("<>=~^");
    auto op = token.substr(0, end);
    if (end == token.npos || !(op.empty() || op == "=" || op == "^" || op == "~" ||
                               op == ">" || op == "<" || op == ">=" || op == "<="))
      throw Error("version_range", "invalid version comparator");
    result.alternatives.back().push_back(
        {std::string(op), Version::parse(token.substr(end))});
  }
  return result;
}

bool Range::Comparator::matches(const Version &candidate) const {
  if (op == "*")
    return true;
  auto order = candidate.precedence(version);
  if (op == ">")
    return order > 0;
  if (op == ">=")
    return order >= 0;
  if (op == "<")
    return order < 0;
  if (op == "<=")
    return order <= 0;
  if (op == "~")
    return order >= 0 && candidate.major == version.major && candidate.minor == version.minor;
  if (op == "^")
    return order >= 0 && candidate.major == version.major &&
           (version.major || (candidate.minor == version.minor &&
                              (version.minor || candidate.patch == version.patch)));
  return order == 0 && (version.build.empty() || candidate.build == version.build);
}

bool Range::matches(const Version &candidate) const {
  for (const auto &clause : alternatives) {
    bool admitted = candidate.prerelease.empty(), accepted = true;
    for (const auto &term : clause) {
      if (!term.matches(candidate)) {
        accepted = false;
        break;
      }
      admitted |= !term.version.prerelease.empty() && sameCore(candidate, term.version);
    }
    if (accepted && admitted)
      return true;
  }
  return false;
}

Manifest Manifest::parse(const Value &input) {
  auto &format = input.at("format").string();
  if (format != Format && format != NativeFormat && format != TransportFormat &&
      format != TypedOptionsFormat && format != ForwardingFormat)
    throw Error("manifest", "unsupported package manifest");
  Manifest manifest;
  manifest.name = input.at("name").string();
  packageName(manifest.name);
  manifest.version = Version::parse(input.at("version").string());
  if (const auto *module = input.find("module"))
    manifest.module = NodeID::parse(module->string());
  if (format == NativeFormat || format == TypedOptionsFormat) {
    if (!manifest.module)
      throw Error("manifest", "a native package needs an export module");
    manifest.native = input.at("native");
    validateNativeContract(manifest.native);
  } else if (format == TransportFormat) {
    if (!manifest.module)
      throw Error("manifest", "a transport package needs an export module");
    manifest.transport = input.at("transport");
    validateTransportContract(manifest.transport);
  } else if (format == ForwardingFormat) {
    manifest.nativeDependency = input.at("native_dependency").string();
    packageName(manifest.nativeDependency);
    if (!manifest.module)
      throw Error("manifest", "a forwarding package needs an export module");
  }
  const auto &deps = input.at("dependencies").object();
  if (deps.size() > 64)
    throw Error("manifest", "at most 64 direct package dependencies");
  for (const auto &[name, value] : deps) {
    packageName(name);
    if (name == manifest.name)
      throw Error("package_cycle", "package depends on itself: " + name);
    manifest.dependencies.emplace(name, Range::parse(value.string()));
  }
  if (!manifest.nativeDependency.empty() &&
      !manifest.dependencies.contains(manifest.nativeDependency))
    throw Error("manifest", "native_dependency must be a direct dependency");
  if (manifest.value() != input)
    throw Error("manifest", "expected canonical package manifest fields");
  return manifest;
}

bool Manifest::hasTypedOptions() const {
  const auto *options = native.isNull() ? nullptr : native.find("options");
  return options && std::ranges::any_of(options->array(), [](const Value &item) {
           return std::holds_alternative<Object>(item.data);
         });
}

Value Manifest::value() const {
  Object deps;
  for (const auto &[name, range] : dependencies)
    deps.emplace(name, range.str());
  Object result{{"format", Format},
                {"name", name},
                {"version", version.str()},
                {"dependencies", std::move(deps)}};
  if (module)
    result["module"] = module->str();
  if (!native.isNull()) {
    result["format"] = hasTypedOptions() ? TypedOptionsFormat : NativeFormat;
    result["native"] = native;
  } else if (!transport.isNull()) {
    result["format"] = TransportFormat;
    result["transport"] = transport;
  } else if (!nativeDependency.empty()) {
    result["format"] = ForwardingFormat;
    result["native_dependency"] = nativeDependency;
  }
  return result;
}

Release Release::parse(const Value &value) {
  Release release{Manifest::parse(value.at("manifest")),
                  Digest::parse(value.at("digest").string())};
  if (!release.manifest.module || release.value() != value)
    throw Error("package", "expected an artifact digest and library manifest with a module");
  return release;
}
Value Release::value() const {
  return Object{{"manifest", manifest.value()}, {"digest", digest.hex()}};
}

Lockfile Lockfile::parse(const Value &input) {
  if (input.at("format").string() != Format || input.at("packages").object().size() > 256)
    throw Error("lockfile", "expected graphc.lock/1 with at most 256 packages");
  Lockfile lock{Manifest::parse(input.at("root")), {}};
  for (const auto &[name, item] : input.at("packages").object())
    lock.packages.emplace(name, Release::parse(item));
  lock.validate();
  if (lock.value() != input)
    throw Error("lockfile", "unexpected lockfile fields");
  return lock;
}

Value Lockfile::value() const {
  Object selected;
  for (const auto &[name, item] : packages)
    selected.emplace(name, item.value());
  return Object{
      {"format", Format}, {"root", root.value()}, {"packages", std::move(selected)}};
}

Digest Lockfile::digest() const { return hash("package-lock/1", encode(value())); }

void Lockfile::validate() const {
  if (packages.size() > 256)
    throw Error("limit", "at most 256 resolved packages");
  (void)Manifest::parse(root.value());
  std::set<std::string> active, complete;
  std::set<NodeID> modules;
  auto visit = [&](auto &recurse, const Manifest &current) -> void {
    if (complete.contains(current.name))
      return;
    if (!active.insert(current.name).second)
      throw Error("package_cycle", "cyclic dependency at " + current.name);
    if (current.module && !modules.insert(*current.module).second)
      throw Error("lockfile", "packages share an export module UUID", current.module->str());
    for (const auto &[name, constraint] : current.dependencies) {
      auto found = packages.find(name);
      if (found == packages.end() || name != found->second.manifest.name ||
          !constraint.matches(found->second.manifest.version))
        throw Error("lockfile",
                    "missing or incompatible package " + name + " for " + current.name);
      recurse(recurse, found->second.manifest);
    }
    active.erase(current.name);
    complete.insert(current.name);
  };
  for (const auto &[name, item] : packages)
    (void)Release::parse(item.value());
  visit(visit, root);
  if (complete.size() != packages.size() + 1)
    throw Error("lockfile", "lockfile contains unreachable packages");
}
} // namespace graphc::packages
