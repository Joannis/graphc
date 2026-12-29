#include "Hosts.h"
#include "Native.h"
#include "graphc/API/JSON.h"
#include "graphc/Lowering/GuardCodes.h"
#include "graphc/Runtime/Capabilities.h"
#include "graphc/Runtime/Executable.h"
#include "graphc/Runtime/Protocol.h"
#include "graphc/Runtime/Service.h"
#include "graphc/Semantics/Module.h"
#include <set>

namespace graphc {
namespace {
using Kind = Type::Kind;
static_assert(MaxParameters == 8 && MaxSlots == 64 && MaxExternalBytes == 65536);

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
  case Kind::Variant:
    return "VARIANT";
  case Kind::Result:
    return "RESULT";
  default:
    break;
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

  std::string add(const Type &t, bool row = false) {
    auto spec = (row ? "row_" : "spec_") + descriptor(t);
    if (!emitted.insert(spec).second)
      return "&" + spec;
    if (t.owner() && !row) {
      auto inner = t.boxed() ? add(t, true) : add(t.element(), t.kind() == Kind::Map);
      source += "static const struct spec " + spec +
                " = {RECORD,\"owner\",1,1,0,NULL,"
                "(const struct spec *const[]){" +
                inner + "}," + std::to_string(t.storageFormat()) + ",UINT64_C(" +
                std::to_string(t.ownerMask()) + ")};\n";
      return "&" + spec;
    }
    std::string labels = "NULL", parts = "NULL";
    if (!t.labels().empty()) {
      labels = "(const char *const[]){";
      for (auto &label : t.labels())
        labels += "\"" + label + "\",";
      labels += "}";
    }
    if (t.kind() == Kind::Variant) {
      // Each arm lists its concrete fields. A null part denotes the next
      // subtree. The arm's bits field stores its payload offset in a row.
      parts = "(const struct spec *const[]){";
      size_t first = 1 + t.recursive();
      for (size_t i = 0; i < t.labels().size(); ++i) {
        auto &fields = t.caseFields(i);
        auto arm = spec + "_arm" + std::to_string(i);
        size_t width = 0;
        std::string keys = "(const char *const[]){", types = "(const struct spec *const[]){";
        for (auto &field : fields) {
          keys += "\"" + field.label + "\",";
          types += field.self() ? "NULL," : add(t.part(field.index)) + ",";
          if (!field.self())
            width += t.part(field.index).width();
        }
        source += "static const struct spec " + arm + " = {RECORD,\"case\"," +
                  std::to_string(width) + "," + std::to_string(fields.size()) + "," +
                  std::to_string(first) + "," + keys + "NULL}," + types + "NULL},0,0};\n";
        first += width;
        parts += "&" + arm + ",";
      }
      source += "static const struct spec " + spec + " = {VARIANT,\"variant\"," +
                std::to_string(t.width()) + "," + std::to_string(t.labels().size()) + "," +
                std::to_string(t.nodeCapacity()) + "," + labels + "," + parts + "},0,0};\n";
      return "&" + spec;
    }
    if (children(t)) {
      parts = "(const struct spec *const[]){";
      for (size_t i = 0; i < children(t); ++i)
        parts += add(t.part(i)) + ",";
      parts += "}";
    }
    auto width = row ? t.offset(t.length() - 1) + t.part(t.length() - 1).width() : t.width();
    source += "static const struct spec " + spec + " = {" + kind(t) + ",\"" +
              std::string(name(t)) + "\"," + std::to_string(width) + "," +
              std::to_string(t.length()) + "," + std::to_string(t.numeric() ? t.bits() : 0) +
              "," + labels + "," + parts + ",0,0};\n";
    return "&" + spec;
  }
};

constexpr std::string_view Platform =
    "#define _DEFAULT_SOURCE 1\n#define _DARWIN_C_SOURCE 1\n"
    "#define _POSIX_C_SOURCE 200809L\n";

std::string nativeBridge(const host::NativePlan *plan, Descriptors &types) {
  if (!plan)
    return {};
  std::string source;
  auto define = [&](std::string name, size_t value) {
    source += "#define " + name + " " + std::to_string(value) + "\n";
  };
  if (!plan->bindings.empty())
    define("GRAPHC_NATIVE_COUNT", plan->bindings.size());
  if (plan->transport || !plan->options.empty()) {
    if (auto &t = plan->transport) {
      source += "#define GRAPHC_TRANSPORT 1\n#define GRAPHC_TRANSPORT_NAME \"" +
                t->capability + "\"\n#define GRAPHC_TRANSPORT_LIBRARY \"" + t->library +
                "\"\n#define GRAPHC_TRANSPORT_VERSION \"" + t->version + "\"\n";
    }
    define("GRAPHC_OPTION_COUNT", plan->options.size());
    source += "static const char *const option_names[] = {";
    for (auto &option : plan->options)
      source += "\"" + option.name + "\",";
    source += "NULL};\n";
    if (plan->hasTypedOptions()) {
      source += "#define GRAPHC_TYPED_OPTIONS 1\nstatic const char *const option_kinds[] = {";
      for (auto &option : plan->options)
        source += "\"" + option.kind + "\",";
      source += "NULL};\n";
    }
    source.append(host::Options);
  }
  if (plan->bindings.empty())
    return source;
  define("GRAPHC_NATIVE_SITES", plan->sites.size());
  if (plan->deadlineMs)
    define("GRAPHC_DEADLINE_MS", plan->deadlineMs);
  if (plan->classified)
    define("GRAPHC_NO_TRANSCRIPT", 1);
  if (plan->pool)
    define("GRAPHC_LEASE_POOL", 1);
  define("GRAPHC_NATIVE_RESOURCES", plan->maxResources);
  define("GRAPHC_NATIVE_CALLS", protocol::MaxCalls);
  source.append(host::Native);
  auto word = [](const auto &id, size_t offset) {
    uint64_t bits = 0;
    for (size_t i = 0; i < 8; ++i)
      bits = (bits << 8) | id.bytes[offset + i];
    return "UINT64_C(" + std::to_string(bits) + "),";
  };
  std::map<std::string, size_t> indices;
  std::set<std::string> providers;
  std::string table = "static const struct native_operation "
                      "native_operations[GRAPHC_NATIVE_COUNT] = {\n";
  for (const auto &[name, binding] : plan->bindings) {
    indices.emplace(name, indices.size());
    const auto &op = binding.operation;
    const auto &sig = op.signature;
    auto symbol = host::providerSymbol(op.version2, binding.adapter);
    if (providers.insert(symbol).second)
      source += std::string("extern const GCNativeProvider") + (op.version2 ? "V2 " : " ") +
                symbol + ";\n";
    // Only validated ASCII names and a restricted ABI version reach C source.
    const char *mode = op.ownership == host::Ownership::Create    ? "NATIVE_CREATE"
                       : op.ownership == host::Ownership::Lease   ? "NATIVE_LEASE"
                       : op.ownership == host::Ownership::Discard ? "NATIVE_DISCARD"
                       : op.ownership == host::Ownership::Retain  ? "NATIVE_RETAIN"
                       : op.ownership == host::Ownership::Borrow  ? "NATIVE_BORROW"
                       : op.ownership == host::Ownership::Release ? "NATIVE_RELEASE"
                                                                  : "NATIVE_VALUE";
    table += (op.version2 ? "{NULL,&" + symbol : "{&" + symbol + ",NULL") + ",\"" +
             binding.library + "\",\"" + binding.version + "\",\"" + name + "\",\"" +
             op.resource + "\"," + mode + "," + std::to_string(binding.maxCalls) + "," +
             std::to_string(sig.inputWidth()) + "," + std::to_string(sig.parameters.size()) +
             "," + types.add(sig.result) + ",{";
    if (sig.parameters.empty())
      table += "NULL";
    for (const auto &p : sig.parameters)
      table += types.add(p.storage()) + ",";
    auto key = capabilityKey(name, sig);
    table += "},{" + word(key, 0) + word(key, 8) + word(key, 16) + word(key, 24) + "},";
    table += "UINT64_C(" + std::to_string(sig.bufferLayout()) + ")," +
             std::to_string(sig.outputKind()) + "," +
             std::to_string(sig.buffers ? sig.buffers->output : 0) + ",{";
    if (sig.buffers && !sig.buffers->inputs.empty()) {
      for (auto bound : sig.buffers->inputs)
        table += std::to_string(bound) + ",";
    } else
      table += "0";
    table += "}," +
             std::to_string(plan->timeouts.contains(name) ? plan->timeouts.at(name) : 0) +
             "},\n";
  }
  source += table + "};\nstatic const struct native_site "
                    "native_sites[GRAPHC_NATIVE_SITES+1] = {\n";
  for (auto &row : plan->sites)
    source += "{" + word(row.origin, 0) + word(row.origin, 8) + std::to_string(row.site) +
              "," + std::to_string(indices.at(row.operation)) + "},\n";
  return source + "{0}};\n";
}

struct Header {
  std::string out;
  std::string location;
  std::set<std::string> emitted;
  bool memoryABI = false;

  void declare(const Type &t) {
    if (t.scalar())
      return;
    auto name = cType(t);
    if (!emitted.insert(name).second)
      return;
    if (t.collection())
      return collection(t, name);
    for (size_t i = 0; i < children(t); ++i)
      declare(t.part(i));
    if (t.kind() == Kind::Variant) {
      out += "\ntypedef struct {\n  uint64_t tag;\n";
      if (t.recursive())
        out += "  uint64_t span;\n";
      for (size_t i = 0; i < t.labels().size(); ++i) {
        std::string fields;
        for (auto &field : t.caseFields(i))
          if (!field.self())
            fields += "    " + cType(t.part(field.index)) + " f_" + field.label + ";\n";
        if (!fields.empty())
          out += "  struct {\n" + fields + "  } as_" + t.labels()[i] + ";\n";
      }
      if (t.recursive())
        out += "} " + name + "_row;\ntypedef struct {\n  " + name + "_row nodes[" +
               std::to_string(t.nodeCapacity()) + "];\n";
    } else if (t.kind() == Kind::Enum) {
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

  // Only the compiler may request the input or whole-owner sentinels.
  // Emit validation at the call site so that a bad descriptor identifies
  // the current function even if another function declared the type first.
  void access(const Type &type, const std::string &value, bool indexed,
              const std::string &indent = "  ") {
    reject(indent, value + ".ticket > INT64_MAX", "invalid_owner");
    bool view = type.kind() == Kind::View;
    if (view)
      reject(indent, value + ".start > INT64_MAX || " + value + ".count > INT64_MAX",
             "bounds");
    out += indent + "uint64_t frame[GC_FRAME_WORDS] = {" +
           std::to_string(type.storageFormat()) + ", " + value + ".ticket, " +
           (view ? value + ".start, " + value + ".count" : "0, UINT64_MAX") +
           (indexed ? ", index" : "") + "};\n";
    out += indent + "graphc_memory(" + value + ".arena, " +
           (indexed ? "GC_AT" : "GC_LENGTH") + location + ", frame);\n";
  }

  std::string layout(const Type &t) {
    auto name = "layout_" + descriptor(t);
    if (!emitted.insert(name).second)
      return "&" + name;
    std::string children;
    for (size_t i = 0; i < t.length(); ++i)
      if (t.part(i).owner())
        children += layout(t.part(i)) + ",";
    if (!children.empty()) {
      out += "static const GCLayout *const " + name + "_children[] = {" + children + "};\n";
      children = name + "_children";
    }
    out += "static const GCLayout " + name + " = {" + std::to_string(t.storageFormat()) +
           ",UINT64_C(" + std::to_string(t.ownerMask()) + ")," +
           (children.empty() ? "NULL" : children) + "};\n";
    return "&" + name;
  }

  void validateDescriptor(const Type &type, const std::string &value) {
    out += "  {\n";
    access(type, value, false, "    ");
    if (type.nested())
      reject("    ",
             "!graphc_matches(" + value + ".arena," + layout(type.storage()) + "," + value +
                 ".ticket," +
                 (type.kind() == Kind::View ? value + ".start," + value + ".count"
                                            : "0,UINT64_MAX") +
                 ")",
             "invalid_owner");
    out += "  }\n";
  }

  // A nested import consumes packed values, never host tickets. Accessors
  // produce typed read-only loans and cannot detach or duplicate a child.
  void tree(const Type &t, const std::string &name) {
    const auto &s = t.storage();
    auto spec = layout(s);
    auto format = std::to_string(s.storageFormat());
    bool view = t.kind() == Kind::View;
    out += "\ntypedef struct { GCMemory *arena; uint64_t ticket;";
    if (view)
      out += " uint64_t start, count;";
    out += " } " + name + ";\n";
    out += "static inline int " + name +
           "_import(GCMemory *m, const uint8_t *bytes, uint64_t length, " + name +
           " *value) {\n"
           "  if (!m || !value) return GC_INVALID_OWNER;\n"
           "  uint64_t ticket;\n"
           "  int error = graphc_import(m," +
           format +
           ",bytes,length,&ticket);\n"
           "  if (error) return error;\n"
           "  if (!graphc_matches(m," +
           spec +
           ",ticket,0,UINT64_MAX)) {\n"
           "    graphc_release(m,ticket);\n"
           "    return GC_INVALID_OWNER;\n  }\n"
           "  value->arena = m;\n  value->ticket = ticket;\n";
    if (view)
      out += "  uint64_t frame[GC_FRAME_WORDS] = {" + format +
             ",ticket,0,UINT64_MAX};\n"
             "  graphc_dispatch(m,GC_LENGTH,frame);\n"
             "  value->start = 0;\n  value->count = frame[0];\n";
    out += "  return 0;\n}\n";
    if (!view)
      out += "static inline int " + name + "_export(" + name +
             " value, uint8_t *bytes, uint64_t capacity, uint64_t *size) {\n"
             "  return graphc_export(value.arena," +
             format + ",value.ticket,bytes,capacity,size);\n}\n";
    if (!s.boxed()) {
      out += "static inline uint64_t " + name + "_length(" + name + " value) {\n";
      access(t, "value", false);
      out += "  return frame[0];\n}\n";
    }
    for (size_t i = 0; i < (s.boxed() ? s.length() : 1); ++i) {
      auto part = (s.boxed() ? s.part(i) : s.element()).readType();
      declare(part);
      auto item = cType(part);
      auto method = s.boxed() ? "_get_" + s.labels()[i] : "_at";
      out += "static inline " + item + " " + name + method + "(" + name + " value" +
             (s.boxed() ? "" : ", uint64_t index") + ") {\n";
      if (!s.boxed()) {
        access(t, "value", true);
      } else {
        out += "  uint64_t frame[GC_FRAME_WORDS] = {" + format + ",value.ticket," +
               (view ? "value.start,value.count" : "0,UINT64_MAX") + "," +
               std::to_string(s.offset(i)) + "," +
               std::to_string(part.borrowed() ? 0 : part.width()) +
               "};\n"
               "  graphc_memory(value.arena,GC_FIELD" +
               location + ",frame);\n";
      }
      out += "  " + item + " result;\n";
      if (part.borrowed()) {
        out += "  result.arena = value.arena;\n  result.ticket = frame[0];\n"
               "  result.start = frame[1];\n  result.count = frame[2];\n";
      } else {
        out += "  int64_t outputs[64];\n  memcpy(outputs,frame," +
               std::to_string(part.width() * 8) + ");\n";
        transfer(part, "result", 0, false);
      }
      out += "  return result;\n}\n";
    }
  }

  // Host code can import native inline items into a caller-owned arena once,
  // pass the resulting descriptor across calls and read it without copying
  // the backing allocation. The graph sees only invocation-local words.
  void collection(const Type &t, const std::string &name) {
    bool view = t.kind() == Kind::View;
    const auto &storage = t.storage();
    if (storage.nested())
      return tree(t, name);
    auto item = storage.kind() == Kind::Bytes  ? Type(Type::U8)
                : storage.kind() == Kind::Text ? Type(Type::U32)
                                               : t.element();
    declare(item);
    auto element = cType(item);
    auto format = std::to_string(t.storageFormat());
    bool table = storage.kind() == Kind::Map || storage.kind() == Kind::Set;
    out += "\ntypedef struct { GCMemory *arena; uint64_t ticket;";
    if (view)
      out += " uint64_t start, count;";
    out += " } " + name + ";\n";
    out += "static inline int " + name + "_init(GCMemory *memory, const " + element +
           " *items, uint64_t count, " + name +
           " *value) {\n"
           "  if (!memory || !value || (!items && count)) return GC_INVALID_OWNER;\n"
           "  uint64_t init[GC_FRAME_WORDS] = {" +
           format +
           ", count};\n"
           "  int error = graphc_dispatch(memory, GC_ALLOC, init);\n"
           "  if (error) return error;\n"
           "  for (uint64_t i = 0; i < count; ++i) {\n"
           "    int64_t inputs[64] = {0};\n";
    transfer(item, "items[i]", 0, true, "    ");
    out += "    uint64_t frame[GC_FRAME_WORDS] = {" + format +
           ", init[0], 0, UINT64_MAX};\n"
           "    memcpy(frame + 4, inputs, " +
           std::to_string(item.width() * 8) +
           ");\n"
           "    error = graphc_dispatch(memory, " +
           (table ? "GC_INSERT" : "GC_PUSH") +
           ", frame);\n"
           "    if (error || !frame[0]) {\n"
           "      graphc_release(memory, init[0]);\n"
           "      return error ? error : GC_INVALID_OWNER;\n"
           "    }\n"
           "  }\n"
           "  value->arena = memory;\n"
           "  value->ticket = init[0];\n";
    if (view)
      out += "  value->start = 0;\n  value->count = count;\n";
    out += "  return 0;\n}\n";
    out += "static inline uint64_t " + name + "_length(" + name + " value) {\n";
    access(t, "value", false);
    out += "  return frame[0];\n}\n";
    out += "static inline " + element + " " + name + "_at(" + name +
           " value, uint64_t index) {\n";
    access(t, "value", true);
    out += "  int64_t outputs[64];\n"
           "  memcpy(outputs, frame, " +
           std::to_string(item.width() * 8) +
           ");\n"
           "  " +
           element + " result;\n";
    transfer(item, "result", 0, false);
    out += "  return result;\n}\n";
  }

  void parameter(const Signature &sig, size_t i, size_t start) {
    const auto &type = sig.parameters[i];
    auto arg = "a" + std::to_string(i);
    if (!type.collection())
      return transfer(type, arg, start, true);
    bool view = type.kind() == Kind::View;
    reject("  ", arg + ".arena != memory", "invalid_owner");
    for (size_t j = 0; j < i; ++j) {
      const auto &prior = sig.parameters[j];
      if (prior.collection() && (!view || prior.kind() != Kind::View))
        reject("  ",
               "graphc_related(memory, " + arg + ".ticket, a" + std::to_string(j) +
                   ".ticket)",
               "invalid_owner");
    }
    validateDescriptor(type, arg);
    out += "  inputs[" + std::to_string(start) + "] = (int64_t)" + arg + ".ticket;\n";
    if (view)
      out += "  inputs[" + std::to_string(start + 1) + "] = (int64_t)" + arg +
             ".start;\n"
             "  inputs[" +
             std::to_string(start + 2) + "] = (int64_t)" + arg + ".count;\n";
  }

  void variant(const Type &t, const std::string &path, size_t start, bool input,
               const std::string &indent) {
    auto root = path + ".nodes[0].span";
    if (input && t.recursive())
      reject(indent, "!" + root + " || " + root + " > " + std::to_string(t.nodeCapacity()),
             "capacity");
    for (size_t i = 0; i < t.nodeCapacity(); ++i) {
      auto pos = std::to_string(i);
      auto row = t.recursive() ? path + ".nodes[" + pos + "]" : path;
      auto base = start + i * t.nodeWidth();
      auto inner = indent;
      if (input && t.recursive()) {
        out += indent + "if (" + pos + " < " + root + ") {\n";
        inner += "  ";
        reject(inner, "!" + row + ".span || " + row + ".span > " + root + " - " + pos,
               "variant");
        out += inner + "uint64_t next_row = " + pos + " + 1;\n";
      }
      if (input)
        reject(inner, row + ".tag >= " + std::to_string(t.labels().size()), "variant");
      transfer(Type::U64, row + ".tag", base, input, inner);
      if (t.recursive())
        transfer(Type::U64, row + ".span", base + 1, input, inner);
      for (size_t k = 0; k < t.labels().size(); ++k) {
        auto body = inner;
        if (input) {
          out += inner + "if (" + row + ".tag == " + std::to_string(k) + ") {\n";
          body += "  ";
        }
        for (auto &field : t.caseFields(k)) {
          if (!field.self())
            transfer(t.part(field.index), row + ".as_" + t.labels()[k] + ".f_" + field.label,
                     base + t.offset(field.index), input, body);
          else if (input) {
            auto child = path + ".nodes[next_row].span";
            reject(body,
                   "next_row >= " + root + " || !" + child + " || " + child + " > " + root +
                       " - next_row",
                   "variant");
            out += body + "next_row += " + child + ";\n";
          }
        }
        if (input)
          out += inner + "}\n";
      }
      if (input && t.recursive()) {
        reject(inner, "next_row != " + pos + " + " + row + ".span", "variant");
        out += indent + "}\n";
      }
    }
  }

  // Only active inputs are read. Zero initialization canonicalizes the
  // inactive arm of results and all unused sequence elements.
  void transfer(const Type &t, const std::string &path, size_t start, bool input,
                const std::string &indent = "  ") {
    if (t.kind() == Kind::Variant)
      return variant(t, path, start, input, indent);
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
      if (input && t.kind() == Kind::Enum)
        reject(indent, "(uint64_t)" + path + " >= " + std::to_string(t.length()), "variant");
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
    if (sig.effects.memory && !memoryABI) {
      out.append(host::MemoryABI);
      memoryABI = true;
    }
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
    if (sig.effects.memory)
      add("GCMemory *memory", "memory->input, memory->length, memory->sink, "
                              "memory->capacity, memory->written, memory");
    else if (sig.effects.input)
      add("const uint8_t *data, uint64_t size", "data, size");
    if (!sig.effects.memory && sig.effects.output)
      add("uint8_t *sink, uint64_t capacity, uint64_t *written", "sink, capacity, written");
    if (sig.framed()) {
      out += "\nvoid " + entry + "(const int64_t *inputs, int64_t *outputs";
      if (sig.effects.memory)
        out += ", const uint8_t *, uint64_t, uint8_t *, uint64_t, uint64_t *, GCMemory *";
      else if (!capabilities.empty())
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
    if (sig.effects.memory)
      reject("  ", sig.effects.output ? "!memory || !memory->written" : "!memory",
             "invalid_owner");
    size_t start = 0;
    for (size_t i = 0; i < sig.parameters.size(); ++i) {
      parameter(sig, i, start);
      start += sig.parameters[i].width();
    }
    out += "  " + entry + "(inputs, outputs" + pass + ");\n";
    out += "  " + cType(sig.result) + " result;\n";
    if (sig.result.collection()) {
      out += "  result.arena = memory;\n  result.ticket = (uint64_t)outputs[0];\n";
      validateDescriptor(sig.result, "result");
    } else
      transfer(sig.result, "result", 0, false);
    out += "  return result;\n}\n";
  }
};
} // namespace

std::string host::taskAdapter(NodeID id, const Signature &signature, const Value &schedule) {
  Descriptors types;
  std::string source(Platform);
  source += "#define GRAPHC_ENTRY graphc_task_entry\n#define GRAPHC_COUNT " +
            std::to_string(signature.parameters.size()) + "\n";
  source.append(Tasks).append(Guard).append(Frame);
  std::string table = "static const struct spec *const signature[] = {";
  for (auto &param : signature.parameters)
    table += types.add(param) + ",";
  table += types.add(signature.result) + "};\n";
  source.append(types.source).append(table);

  // The host source contains only compiler-derived UUID symbols and
  // checked numeric constants. All channel names stay in the graph.
  auto n = [](const Value &v) { return std::to_string(v.unsignedInteger()); };
  const auto &steps = schedule.at("steps").array();
  std::string jobs;
  for (auto &step : steps) {
    auto symbol = taskSymbol(id, NodeID::parse(step.at("target").string()));
    source += "extern void " + symbol + "(const int64_t *, int64_t *);\n";
    auto &args = step.at("args").array();
    jobs += "{" + symbol + "," + std::to_string(args.size()) + "," + n(step.at("width")) +
            "," + n(step.at("error_width")) + ",{";
    if (args.empty())
      jobs += "{0,0,0}";
    for (auto &arg : args) {
      auto &slice = arg.array();
      jobs += "{" + n(slice.at(0)) + "," + n(slice.at(1)) + "," + n(slice.at(2)) + "},";
    }
    jobs += "}},\n";
  }
  source += "static const GCTaskPlan gc_plan = {" + n(schedule.at("workers")) + "," +
            n(schedule.at("deadline_ms")) + "," + std::to_string(signature.inputWidth()) +
            "," + std::to_string(signature.result.width()) + "," +
            n(schedule.at("channel_bytes")) + "," + std::to_string(steps.size()) + ",{\n" +
            jobs + "}};\n";
  return source.append(TaskCommand).append(FrameCommand);
}

std::string host::adapter(NodeID id, const Signature &signature, size_t memoryBytes,
                          const NativePlan *bindings) {
  if (!signature.capabilities.empty() && !bindings)
    throw Error("capability", "external calls require the execution worker or --native",
                id.str());
  if (signature.framed()) {
    Descriptors types;
    std::string table = "static const struct spec *const signature[] = {";
    std::string layouts = "static const struct gc_argument layouts[] = {";
    auto addType = [&](const Type &type) {
      table += types.add(type.storage()) + ",";
      layouts += "{" + std::to_string(type.collection() ? type.storageFormat() : 0) + "," +
                 std::to_string(type.width()) + "," + (type.borrowed() ? "1" : "0") + "},";
    };
    for (const auto &param : signature.parameters)
      addType(param);
    addType(signature.result);
    table += "};\n";
    layouts += "};\n";
    auto name = hostSymbol(id, true, signature.effects);
    auto prefix = "#define GRAPHC_ENTRY " + name + "\n#define GRAPHC_COUNT " +
                  std::to_string(signature.parameters.size()) + "\n";
    if (signature.effects.input)
      prefix += "#define GRAPHC_MAX_INPUT " + std::to_string(MaxInputBytes) + "\n";
    if (signature.effects.output)
      prefix += "#define GRAPHC_MAX_OUTPUT " + std::to_string(MaxOutputBytes) + "\n";
    if (signature.effects.memory)
      prefix += "#define GRAPHC_MEMORY_BYTES " + std::to_string(memoryBytes) + "\n";
    if (signature.effects.memory && signature.effects.output && !bindings)
      prefix += "#define GRAPHC_STANDALONE_OUTPUT 1\n";
    auto bridge = nativeBridge(bindings, types);
    if (bindings) {
      prefix.insert(0, Platform);
      prefix += "#define GRAPHC_NATIVE_RECORD " + std::to_string(MaxReplayBytes) + "\n";
      // Emit validated interface data as bytes. Never splice operator
      // options, diagnostics or untrusted strings into generated C source.
      auto header = "{\"format\":" + json(replayFormat(signature.capabilities)) +
                    ",\"capabilities\":" + json(capabilityTable(signature.capabilities)) +
                    ",\"calls\":[";
      bridge += "static const char record_header[] = {";
      if (header.size() < MaxReplayBytes)
        for (auto c : header)
          bridge += std::to_string(static_cast<unsigned char>(c)) + ",";
      bridge += "0};\n";
      bridge.append(NativeRecord);
    }
    prefix.append(Guard).append(Frame).append(types.source).append(table);
    if (signature.effects.memory) {
      prefix.append(cMemoryRuntime()).append(MemoryCommand).append(layouts);
    }
    return prefix.append(bridge).append(FrameCommand);
  }
  std::string parameters;
  for (auto type : signature.parameters)
    parameters += type == Type::I64 ? 'i' : 'b';
  auto prefix = "#define GRAPHC_ENTRY " + entrySymbol(id) + "\n#define GRAPHC_PARAMS \"" +
                parameters + "\"\n#define GRAPHC_RETURNS_BOOL " +
                (signature.result == Type::Bool ? "1\n" : "0\n");
  return prefix.append(Guard).append(Command);
}

Signature serviceSignature(const Type &state, bool memory) {
  auto handle = Type::record({{"generation", Type::U64}, {"nonce", Type::U64}});
  auto events =
      Type::enumeration({"start", "bound", "listening", "accepted", "received", "eof", "sent",
                         "closed", "timeout", "disconnected", "shutdown"});
  auto operations =
      Type::enumeration({"bind", "listen", "accept", "receive", "send", "close", "stop"});
  auto event = Type::record({{"kind", events},
                             {"listener", handle},
                             {"peer", handle},
                             {"port", Type::I64},
                             {"size", Type::I64}});
  auto action = Type::record({{"handle", handle},
                              {"kind", operations},
                              {"limit", Type::I64},
                              {"timeout_ms", Type::I64}});
  if (state.kind() == Kind::Mut && memory)
    return {{event, state}, action, {.input = true, .output = true, .memory = true}};
  if (state.indirect() || state.width() > MaxSlots - event.width() ||
      state.depth() >= MaxTypeDepth)
    throw Error("service", "use inline service state or mut<State> with the memory effect");
  return {{event, state},
          Type::record({{"action", action}, {"state", state}}),
          {.input = true, .output = true, .memory = memory}};
}

std::string host::serviceAdapter(NodeID id, const Signature &signature, size_t memoryBytes,
                                 const NativePlan *bindings) {
  auto shape = signature;
  if (bindings)
    shape.capabilities.clear();
  if (shape.parameters.size() != 2 ||
      shape != serviceSignature(shape.parameters[1], shape.effects.memory))
    throw Error("service",
                "expected (event, state) -> {action, state} or (event, mut<State>) -> action "
                "with input and output. External calls need --native. See graph.describe "
                "topic service",
                id.str());
  Descriptors types;
  auto state = types.add(signature.parameters[1].storage());
  auto result = types.add(signature.result);
  std::string source = std::string(Platform) + "#define GRAPHC_ENTRY " +
                       hostSymbol(id, true, signature.effects) +
                       "\n#define GRAPHC_MAX_INPUT " + std::to_string(MaxInputBytes) +
                       "\n#define GRAPHC_MAX_OUTPUT " + std::to_string(MaxOutputBytes) + "\n";
  auto define = [&](std::string name, int value) {
    source += "#define " + name + " " + std::to_string(value) + "\n";
  };
  define("DEFAULT_STEP_MS", DefaultStepMs);
  define("DEFAULT_CONNECTION_MS", DefaultConnectionMs);
  define("MAX_SERVICE_SEED_JSON", MaxServiceSeedJSON);
  if (bindings && bindings->transport)
    define("DEFAULT_HANDSHAKE_MS", DefaultHandshakeMs);
  define("MAX_SERVICE_TIMEOUT_MS", MaxServiceTimeoutMs);
  define("MAX_PEER_STEPS", MaxConnectionSteps);
  define("MAX_CONNECTIONS", MaxServiceConnections);
  define("MAX_BACKLOG", MaxServiceBacklog);
  define("MAX_CONCURRENT_PEERS", MaxConcurrentPeers);
  define("MAX_WORKERS", MaxServiceWorkers);
  define("DEFAULT_BUFFER_BYTES", DefaultServiceBufferBytes);
  define("MAX_BUFFER_BYTES", MaxServiceBufferBytes);
  define("DEFAULT_SHUTDOWN_MS", DefaultShutdownMs);
  if (signature.parameters[1].borrowed())
    source += "#define GRAPHC_STATE_BYTES " + std::to_string(MaxCollectionBytes) + "\n";
  if (signature.effects.memory)
    source += "#define GRAPHC_MEMORY_BYTES " + std::to_string(memoryBytes) + "\n";
  auto bridge = nativeBridge(bindings, types);
  source.append(Guard).append(Frame).append(types.source);
  source += "static const struct spec *const state_type = " + state +
            ", *const reply_type = " + result + ";\n";
  if (signature.effects.memory)
    source.append(cMemoryRuntime()).append(MemoryCommand);
  return source.append(bridge).append(Service).append(Scheduler);
}

std::string cFunction(NodeID id) { return "call_" + symbol(id); }
std::string cExportName(std::string_view label) {
  if (!Module::validName(label))
    throw Error("module", "invalid public name");
  return "graphc_export_" + std::string(label);
}
std::string_view cFailureHandler() { return host::Guard; }
std::string cMemoryRuntime() { return std::string(host::MemoryABI).append(host::Memory); }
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
    if (snapshot.at(unit.id).payload.find("tasks"))
      throw Error("task_group", "task entries require a scheduler, use an executable",
                  unit.id.str());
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
