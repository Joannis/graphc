#include "Hosts.h"
#include "graphc/Runtime/Executable.h"
#include "graphc/Semantics/Module.h"
#include <set>

namespace graphc {
namespace {
using Kind = Type::Kind;
static_assert(MaxParameters == 8 && MaxSlots == 64);

std::string descriptor(const Type &t) { return hash("c-type", encode(t.value())).hex(); }

const char *kind(const Type &t) {
  switch (t.kind()) {
  case Kind::Integer:
    return "INTEGER";
  case Kind::Boolean:
    return "BOOLEAN";
  case Kind::Array:
    return "ARRAY";
  case Kind::Record:
    return "RECORD";
  case Kind::Enum:
    return "ENUMERATION";
  case Kind::Result:
    return "RESULT";
  }
  throw Error("type", "unknown command adapter type");
}

size_t children(const Type &t) {
  if (t.kind() == Kind::Array)
    return 1;
  if (t.kind() == Kind::Enum)
    return 0;
  return t.length();
}

// Labels are checked ASCII identifiers. Graph metadata and arbitrary payload
// strings never enter the translation unit passed to the host C compiler.
struct Descriptors {
  std::string source;
  std::set<std::string> emitted;

  std::string add(const Type &t) {
    auto spec = "spec_" + descriptor(t);
    if (!emitted.insert(spec).second)
      return "&" + spec;
    std::string labels = "NULL", parts = "NULL";
    if (!t.labels().empty()) {
      labels = "(const char *const[]){";
      for (auto &label : t.labels())
        labels += "\"" + label + "\",";
      labels += "}";
    }
    if (children(t)) {
      parts = "(const struct spec *const[]){";
      for (size_t i = 0; i < children(t); ++i)
        parts += add(t.part(i)) + ",";
      parts += "}";
    }
    source += "static const struct spec " + spec + " = {" + kind(t) + "," +
              std::to_string(t.width()) + "," + std::to_string(t.length()) + "," + labels +
              "," + parts + "};\n";
    return "&" + spec;
  }
};

struct Header {
  std::string out;
  std::set<std::string> emitted;

  void declare(const Type &t) {
    if (t.scalar())
      return;
    auto name = cType(t);
    if (!emitted.insert(name).second)
      return;
    for (size_t i = 0; i < children(t); ++i)
      declare(t.part(i));
    if (t.kind() == Kind::Enum) {
      out += "\ntypedef enum {\n";
      for (size_t i = 0; i < t.length(); ++i)
        out += "  " + name + "_" + t.labels()[i] + " = " + std::to_string(i) + ",\n";
    } else {
      out += "\ntypedef struct {\n";
      if (t.kind() == Kind::Result)
        out += "  bool ok;\n  " + cType(t.part(0)) + " value;\n  " + cType(t.part(1)) +
               " error;\n";
      else if (t.kind() == Kind::Array)
        out += "  " + cType(t.part(0)) + " items[" + std::to_string(t.length()) + "];\n";
      else
        for (size_t i = 0; i < t.length(); ++i)
          out += "  " + cType(t.part(i)) + " f_" + t.labels()[i] + ";\n";
    }
    out += "} " + name + ";\n";
  }

  // Read only the active arm of input results. Zero initialization canonicalizes
  // every inactive word. All output fields are initialized, including inactive ones.
  void transfer(const Type &t, const std::string &path, size_t start, bool input,
                const std::string &indent = "  ") {
    auto slot = std::string(input ? "inputs[" : "outputs[") + std::to_string(start) + "]";
    if (t.scalar() || t.kind() == Kind::Enum) {
      if (input)
        out += indent + slot + " = (int64_t)" + path + ";\n";
      else
        out += indent + path + " = (" + cType(t) + ")" + slot + ";\n";
      return;
    }
    if (t.kind() == Kind::Result) {
      transfer(Type::Bool, path + ".ok", start, input, indent);
      if (input)
        out += indent + "if (" + path + ".ok) {\n";
      transfer(t.part(0), path + ".value", start + t.offset(0), input, indent + "  ");
      if (input)
        out += indent + "} else {\n";
      transfer(t.part(1), path + ".error", start + t.offset(1), input, indent + "  ");
      if (input)
        out += indent + "}\n";
      return;
    }
    for (size_t i = 0; i < t.length(); ++i) {
      auto suffix = t.kind() == Kind::Array ? ".items[" + std::to_string(i) + "]"
                                            : ".f_" + t.labels()[i];
      transfer(t.part(i), path + suffix, start + t.offset(i), input, indent);
    }
  }

  void function(NodeID id, const Signature &sig) {
    declare(sig.result);
    for (const auto &param : sig.parameters)
      declare(param);
    auto entry = hostSymbol(id, sig.framed(), sig.effects);
    std::string capabilities, pass;
    auto add = [&](std::string declaration, std::string names) {
      if (!capabilities.empty())
        capabilities += ", ";
      capabilities += declaration;
      pass += ", " + names;
    };
    if (sig.effects.input)
      add("const uint8_t *data, uint64_t size", "data, size");
    if (sig.effects.output)
      add("uint8_t *sink, uint64_t capacity, uint64_t *written", "sink, capacity, written");
    if (sig.framed()) {
      out += "\nvoid " + entry + "(const int64_t *inputs, int64_t *outputs";
      if (!capabilities.empty())
        out += ", " + capabilities;
      out += ");\n";
    } else {
      out += "\nint64_t " + entry +
             "(int64_t,int64_t,int64_t,int64_t,int64_t,int64_t,int64_t,int64_t);\n";
    }
    out += "static inline " + cType(sig.result) + " " + cFunction(id) + "(" + capabilities;
    if (capabilities.empty() && sig.parameters.empty())
      out += "void";
    for (size_t i = 0; i < sig.parameters.size(); ++i)
      out += (i || !capabilities.empty() ? ", " : "") + cType(sig.parameters[i]) + " a" +
             std::to_string(i);
    if (!sig.framed()) {
      out += ") {\n  return " + entrySymbol(id) + "(";
      for (size_t i = 0; i < MaxParameters; ++i) {
        if (i)
          out += ", ";
        out += i < sig.parameters.size() ? "a" + std::to_string(i) : "0";
      }
      out += sig.result == Type::Bool ? ") != 0;\n}\n" : ");\n}\n";
      return;
    }
    out += ") {\n  int64_t inputs[64] = {0}, outputs[64] = {0};\n";
    size_t start = 0;
    for (size_t i = 0; i < sig.parameters.size(); ++i) {
      transfer(sig.parameters[i], "a" + std::to_string(i), start, true);
      start += sig.parameters[i].width();
    }
    out += "  " + entry + "(inputs, outputs" + pass + ");\n";
    out += "  " + cType(sig.result) + " result;\n";
    transfer(sig.result, "result", 0, false);
    out += "  return result;\n}\n";
  }
};
} // namespace

std::string host::adapter(NodeID id, const Signature &signature) {
  if (signature.framed()) {
    Descriptors types;
    std::string table = "static const struct spec *const signature[] = {";
    for (const auto &param : signature.parameters)
      table += types.add(param) + ",";
    table += types.add(signature.result) + "};\n";
    auto name = hostSymbol(id, true, signature.effects);
    auto prefix = "#define GRAPHC_ENTRY " + name + "\n#define GRAPHC_COUNT " +
                  std::to_string(signature.parameters.size()) + "\n";
    if (signature.effects.input)
      prefix += "#define GRAPHC_MAX_INPUT " + std::to_string(MaxInputBytes) + "\n";
    if (signature.effects.output)
      prefix += "#define GRAPHC_MAX_OUTPUT " + std::to_string(MaxOutputBytes) + "\n";
    return prefix.append(Guard)
        .append(Frame)
        .append(types.source)
        .append(table)
        .append(FrameCommand);
  }
  std::string parameters;
  for (auto type : signature.parameters)
    parameters += type == Type::I64 ? 'i' : 'b';
  auto prefix = "#define GRAPHC_ENTRY " + entrySymbol(id) + "\n#define GRAPHC_PARAMS \"" +
                parameters + "\"\n#define GRAPHC_RETURNS_BOOL " +
                (signature.result == Type::Bool ? "1\n" : "0\n");
  return prefix.append(Guard).append(Command);
}

std::string cFunction(NodeID id) { return "call_" + symbol(id); }
std::string cExportName(std::string_view label) {
  if (!Module::validName(label))
    throw Error("module", "invalid public name");
  return "graphc_export_" + std::string(label);
}
std::string_view cFailureHandler() { return host::Guard; }
std::string cType(const Type &t) {
  if (t.scalar())
    return t == Type::I64 ? "int64_t" : "bool";
  return "graphc_t_" + descriptor(t);
}

namespace {
std::string renderHeader(const Snapshot &snapshot, const ExportTable &exports,
                         std::span<const CompiledUnit> units) {
  Header header;
  header.out = R"header(#pragma once
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
[[noreturn]]
#else
_Noreturn
#endif
void graphc_fail(int64_t code, uint64_t high, uint64_t low, uint64_t site);
)header";
  std::multimap<NodeID, std::string> aliases;
  for (const auto &[label, binding] : exports.names)
    aliases.emplace(binding.target, cExportName(label));
  for (auto &unit : units) {
    const auto &node = snapshot.at(unit.id);
    if (node.kind != NodeKind::Function)
      throw Error("type", "expected a function", unit.id.str());
    header.function(unit.id, Signature::fromPayload(node.payload));
    auto [first, end] = aliases.equal_range(unit.id);
    for (auto it = first; it != end; ++it)
      header.out += "#define " + it->second + " " + cFunction(unit.id) + "\n";
  }
  return header.out + "\n#ifdef __cplusplus\n}\n#endif\n";
}
} // namespace

std::string cHeader(const Snapshot &snapshot, std::span<const CompiledUnit> units) {
  return renderHeader(snapshot, publicExports(snapshot), units);
}
std::string cHeader(Engine &engine, std::span<const CompiledUnit> units) {
  return renderHeader(engine.view(), publicExports(engine), units);
}
} // namespace graphc
