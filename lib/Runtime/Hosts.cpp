#include "Hosts.h"
#include "graphc/Lowering/GuardCodes.h"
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
    return t.isSigned() ? "INTEGER" : "UNSIGNED_INTEGER";
  case Kind::Float:
    return "FLOATING";
  case Kind::Boolean:
    return "BOOLEAN";
  case Kind::Array:
    return "ARRAY";
  case Kind::Vector:
    return "VECTOR";
  case Kind::String:
    return "STRING";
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
  if (t.kind() == Kind::Array || t.kind() == Kind::Vector)
    return 1;
  if (t.kind() == Kind::Enum || t.kind() == Kind::String)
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
    source += "static const struct spec " + spec + " = {" + kind(t) + ",\"" +
              std::string(name(t)) + "\"," + std::to_string(t.width()) + "," +
              std::to_string(t.length()) + "," + std::to_string(t.numeric() ? t.bits() : 0) +
              "," + labels + "," + parts + "};\n";
    return "&" + spec;
  }
};

struct Header {
  std::string out;
  std::string location;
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
      else if (t.kind() == Kind::Array || t.sequence()) {
        if (t.sequence())
          out += "  uint64_t length;\n";
        auto item = t.kind() == Kind::String ? "uint32_t" : cType(t.part(0));
        out += "  " + item + " items[" + std::to_string(t.length()) + "];\n";
      } else
        for (size_t i = 0; i < t.length(); ++i)
          out += "  " + cType(t.part(i)) + " f_" + t.labels()[i] + ";\n";
    }
    out += "} " + name + ";\n";
  }

  void reject(const std::string &indent, const std::string &test, std::string_view reason) {
    out += indent + "if (" + test + ") graphc_fail(" + std::to_string(guardCode(reason)) +
           location + ");\n";
  }

  // Only active inputs are read. Zero initialization canonicalizes the
  // inactive arm of results and all unused sequence elements.
  void transfer(const Type &t, const std::string &path, size_t start, bool input,
                const std::string &indent = "  ") {
    auto slot = std::string(input ? "inputs[" : "outputs[") + std::to_string(start) + "]";
    if (t.kind() == Kind::Float || t == Type::U64) {
      // Copy the representation, avoiding aliasing and out-of-range signed
      // conversions. Binary32 occupies only the low half of a frame word.
      if (t == Type::F32) {
        if (input)
          out += indent + "{ uint32_t bits; memcpy(&bits, &" + path + ", sizeof(bits)); " +
                 slot + " = bits; }\n";
        else
          out += indent + "{ uint32_t bits = (uint32_t)" + slot + "; memcpy(&" + path +
                 ", &bits, sizeof(bits)); }\n";
      } else {
        out += indent + "memcpy(&" + (input ? slot : path) + ", &" + (input ? path : slot) +
               ", sizeof(uint64_t));\n";
      }
      if (input && t.kind() == Kind::Float) {
        std::string exponent =
            t == Type::F32 ? "UINT64_C(0x7f800000)" : "UINT64_C(0x7ff0000000000000)";
        std::string sign =
            t == Type::F32 ? "UINT64_C(0x80000000)" : "UINT64_C(0x8000000000000000)";
        reject(indent, "((uint64_t)" + slot + " & " + exponent + ") == " + exponent,
               "numeric");
        out += indent + "if ((uint64_t)" + slot + " == " + sign + ") " + slot + " = 0;\n";
      }
      return;
    }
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
    if (t.sequence()) {
      if (input) {
        reject(indent, path + ".length > " + std::to_string(t.length()), "capacity");
        out += indent + slot + " = (int64_t)" + path + ".length;\n";
      } else {
        out += indent + path + ".length = (uint64_t)" + slot + ";\n";
      }
      for (size_t i = 0; i < t.length(); ++i) {
        auto item = path + ".items[" + std::to_string(i) + "]";
        auto inner = input ? indent + "  " : indent;
        if (input) {
          out += indent + "if (" + path + ".length > " + std::to_string(i) + ") {\n";
          if (t.kind() == Kind::String)
            reject(inner,
                   item + " > 0x10ffff || (" + item + " >= 0xd800 && " + item + " <= 0xdfff)",
                   "unicode");
        }
        transfer(t.kind() == Kind::String ? Type::U32 : t.part(i), item, start + t.offset(i),
                 input, inner);
        if (input)
          out += indent + "}\n";
      }
      return;
    }
    for (size_t i = 0; i < t.length(); ++i) {
      auto suffix = t.kind() == Kind::Array ? ".items[" + std::to_string(i) + "]"
                                            : ".f_" + t.labels()[i];
      transfer(t.part(i), path + suffix, start + t.offset(i), input, indent);
    }
  }

  void function(NodeID id, const Signature &sig) {
    if (!sig.capabilities.empty())
      throw Error("capability", "external calls require the execution worker", id.str());
    auto word = [&](size_t offset) {
      uint64_t bits = 0;
      for (size_t i = 0; i < 8; ++i)
        bits = (bits << 8) | id.bytes[offset + i];
      return ", UINT64_C(" + std::to_string(bits) + ")";
    };
    location = word(0) + word(8) + ", 0";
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
  if (!signature.capabilities.empty())
    throw Error("capability", "external calls require the execution worker", id.str());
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
  if (t.kind() == Kind::Integer)
    return std::string(t.isSigned() ? "int" : "uint") + std::to_string(t.bits()) + "_t";
  if (t.kind() == Kind::Float)
    return t == Type::F32 ? "float" : "double";
  if (t.kind() == Kind::Boolean)
    return "bool";
  return "graphc_t_" + descriptor(t);
}

namespace {
std::string renderHeader(const Snapshot &snapshot, const ExportTable &exports,
                         std::span<const CompiledUnit> units) {
  Header header;
  header.out = R"header(#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

/* Native calls require the default IEEE floating-point environment, including
   round-to-nearest ties-to-even, gradual underflow and masked exceptions.
   Even functions with integer signatures may use floating point internally. */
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
    header.function(unit.id, readSignature(snapshot, unit.id));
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
