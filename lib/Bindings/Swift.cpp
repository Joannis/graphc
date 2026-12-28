#include "Generators.h"
#include "graphc/API/JSON.h"
#include <algorithm>
#include <set>

// Every identifier in the output is a checked ASCII label, a compiler symbol
// or a constant. Display names are filtered. No other graph text is emitted.
namespace graphc::bindings {
namespace {
using Names = std::set<std::string>;

constexpr std::string_view Module = "GraphCProgram";
constexpr std::string_view Digits = "0123456789";

const std::map<std::string, std::string, std::less<>> Scalars{
    {"i8", "Int8"},   {"i16", "Int16"},  {"i32", "Int32"},  {"i64", "Int64"},
    {"u8", "UInt8"},  {"u16", "UInt16"}, {"u32", "UInt32"}, {"u64", "UInt64"},
    {"f32", "Float"}, {"f64", "Double"}, {"bool", "Bool"}};

// Members that Swift defines on every type or that a conformance synthesizes.
const Names Members{"Protocol",  "Self", "Type",     "allCases", "hash",
                    "hashValue", "init", "rawValue", "self"};

const Names Keywords{"Any",
                     "as",
                     "associatedtype",
                     "await",
                     "break",
                     "case",
                     "catch",
                     "class",
                     "continue",
                     "default",
                     "defer",
                     "deinit",
                     "do",
                     "else",
                     "enum",
                     "extension",
                     "fallthrough",
                     "false",
                     "fileprivate",
                     "for",
                     "func",
                     "guard",
                     "if",
                     "import",
                     "in",
                     "inout",
                     "internal",
                     "is",
                     "let",
                     "nil",
                     "operator",
                     "precedencegroup",
                     "private",
                     "protocol",
                     "public",
                     "repeat",
                     "rethrows",
                     "return",
                     "static",
                     "struct",
                     "subscript",
                     "super",
                     "switch",
                     "throw",
                     "throws",
                     "true",
                     "try",
                     "typealias",
                     "var",
                     "where",
                     "while"};

std::string quoted(const std::string &name) {
  return Keywords.contains(name) ? "`" + name + "`" : name;
}

// Other keywords warn when quoted as the label of a call argument.
std::string argument(const std::string &name) {
  return name == "inout" ? quoted(name) : name;
}

std::string claim(const std::string &name, Names &taken) {
  auto result = name;
  for (size_t n = 2; !taken.insert(result).second; ++n)
    result = name + "_" + std::to_string(n);
  return result;
}

// `rally_state` becomes `RallyState`. Names that are not labels yield nothing.
std::string typeName(std::string_view label) {
  std::string result;
  bool upper = true;
  for (char c : label) {
    bool lower = c >= 'a' && c <= 'z';
    bool letter = lower || (c >= 'A' && c <= 'Z');
    if (c == '_' || c == ' ' || c == '-') {
      upper = true;
      continue;
    }
    if (!letter && (result.empty() || Digits.find(c) == Digits.npos))
      return {};
    result += lower && upper ? static_cast<char>(c - 'a' + 'A') : c;
    upper = false;
  }
  return result.size() > 63 ? std::string() : result;
}

const std::string *name(const Value &layout) {
  return std::get_if<std::string>(&layout.data);
}
// The keyword that distinguishes a structural descriptor.
std::string kind(const Value &layout) {
  // A bare `string` is an owned collection. The bounded form is an object.
  if (const auto *scalar = name(layout))
    return *scalar == "string" ? "text" : *scalar;
  if (layout.find("ok"))
    return "result";
  if (layout.find("vector"))
    return layout.find("capacity") ? "vector" : "list";
  for (auto key :
       {"array", "string", "record", "enum", "variant", "map", "set", "view", "mut"})
    if (layout.find(key))
      return key;
  throw Error("bind", "unknown type descriptor " + json(layout));
}
bool borrowed(const std::string &kind) { return kind == "view" || kind == "mut"; }
bool owned(const std::string &kind) {
  return kind == "text" || kind == "bytes" || kind == "list" || kind == "map" ||
         kind == "set";
}

std::string limit(const Value &layout) {
  auto k = kind(layout);
  if (k == "array")
    return "Exactly " + std::to_string(layout.at("length").integer()) + " elements.";
  if (k == "vector")
    return "At most " + std::to_string(layout.at("capacity").integer()) + " elements.";
  if (k == "string")
    return "At most " + std::to_string(layout.at("string").integer()) + " Unicode scalars.";
  if (k == "variant" && layout.find("capacity"))
    return "At most " + std::to_string(layout.at("capacity").integer()) + " nodes.";
  return {};
}

struct Writer {
  const Array &manifest;
  const Object &types;
  std::map<std::string, std::string> index;   // Canonical descriptor to C type.
  std::map<std::string, std::string> nominal; // C type to Swift name.
  Names taken{Members}, errors, converted;
  std::string api, declarations, conversions;
  bool failure = false, io = false, arena = false;

  explicit Writer(const Array &records)
      : manifest(records), types(records.front().at("binding").at("types").object()) {
    taken.insert({"Any", "Failure", "GraphC", "Swift", "C" + std::string(Module)});
    for (const auto &[type, entry] : types)
      index.emplace(json(entry.at("layout")), type);
  }

  const std::string &ctype(const Value &layout) const { return index.at(json(layout)); }
  std::string cspelling(const Value &layout) const {
    if (const auto *scalar = name(layout); scalar && Scalars.contains(*scalar))
      return "Swift." + Scalars.at(*scalar);
    return ctype(layout);
  }

  // Reject anything without a complete ownership story before writing code.
  void check(const Value &layout, const std::string &label, bool top) {
    auto k = kind(layout);
    if (Scalars.contains(k) || k == "string" || k == "enum")
      return;
    auto reject = [&](const std::string &what) {
      throw Error("bind",
                  "Swift bindings do not support " + what + ", used by export " + label);
    };
    if (borrowed(k))
      return check(layout.at(k), label, top);
    if (k == "map" || k == "set")
      reject("owned maps and sets");
    if (owned(k)) {
      if (!top)
        reject("owned collections inside other values");
      if (k == "list")
        check(layout.at("vector"), label, false);
    } else if (k == "array" || k == "vector") {
      check(layout.at(k), label, false);
    } else if (k == "record") {
      for (const auto &[field, type] : layout.at(k).object())
        check(type, label, false);
    } else if (k == "variant") {
      for (const auto &[tag, fields] : layout.at(k).object())
        for (const auto &[field, type] : fields.object())
          if (type != "self")
            check(type, label, false);
    } else if (k == "result") {
      check(layout.at("ok"), label, false);
      check(layout.at("error"), label, false);
    } else {
      reject("type " + k);
    }
  }

  // Declared names win. Anonymous shapes are named by their first use, in
  // export order. Every use of one shape shares one declaration.
  void assign(const Value &layout, const std::string &hint, bool declared) {
    auto k = kind(layout);
    if (Scalars.contains(k) || k == "string" || k == "text" || k == "bytes")
      return;
    if (borrowed(k) || k == "array" || k == "vector")
      return assign(layout.at(k), hint, declared);
    if (k == "list")
      return assign(layout.at("vector"), hint, declared);
    if (k == "result") {
      if (auto e = kind(layout.at("error")); e == "record" || e == "enum" || e == "variant")
        errors.insert(ctype(layout.at("error")));
      else
        failure = true;
      assign(layout.at("ok"), hint + "Value", declared);
      return assign(layout.at("error"), hint + "Error", declared);
    }
    const auto &type = ctype(layout);
    if (declared) {
      if (nominal.contains(type))
        return;
      for (const auto &label : types.at(type).at("names").array()) {
        auto swift = typeName(label.string());
        if (swift.empty())
          continue;
        swift = claim(swift, taken);
        if (auto [it, first] = nominal.emplace(type, swift); !first)
          declarations += "  public typealias " + swift + " = " + it->second + "\n\n";
      }
    } else if (!nominal.contains(type)) {
      nominal.emplace(type, claim(hint, taken));
    }
    if (k == "enum")
      return;
    auto part = [&](const std::string &label, const Value &field) {
      if (field != "self")
        assign(field, hint + typeName(label), declared);
    };
    for (const auto &[label, item] : layout.at(k).object())
      if (k == "record")
        part(label, item);
      else
        for (const auto &[field, type] : item.object())
          part(label + "_" + field, type);
  }

  std::string spelling(const Value &layout) {
    auto k = kind(layout);
    if (auto scalar = Scalars.find(k); scalar != Scalars.end())
      return "Swift." + scalar->second;
    if (k == "string" || k == "text")
      return "Swift.String";
    if (k == "bytes")
      return "[Swift.UInt8]";
    if (borrowed(k))
      return spelling(layout.at(k));
    if (k == "array" || k == "vector" || k == "list")
      return "[" + spelling(layout.at(k == "list" ? "vector" : k)) + "]";
    if (k == "result") {
      auto error = spelling(layout.at("error"));
      if (!nominalError(layout))
        error = "GraphC.Failure<" + error + ">";
      return "Swift.Result<" + spelling(layout.at("ok")) + ", " + error + ">";
    }
    return "GraphC." + nominal.at(ctype(layout));
  }
  bool nominalError(const Value &result) {
    const auto *error = result.find("error");
    return !name(*error) && errors.contains(ctype(*error));
  }

  // Calls to one conversion function per C type, emitted on first use.
  std::string toC(const Value &layout, const std::string &value) {
    if (Scalars.contains(kind(layout)))
      return value;
    convert(layout);
    return "_c_" + ctype(layout) + "(" + value +
           (borrowed(kind(layout)) || owned(kind(layout)) ? ", memory)" : ")");
  }
  std::string fromC(const Value &layout, const std::string &value) {
    if (Scalars.contains(kind(layout)))
      return value;
    convert(layout);
    return "_s_" + ctype(layout) + "(" + value + ")";
  }

  void convert(const Value &layout) {
    const auto &type = ctype(layout);
    if (!converted.insert(type).second)
      return;
    auto k = kind(layout);
    if (borrowed(k) || owned(k))
      return collection(layout, type);
    std::string in, out;
    auto swift = spelling(layout);
    if (k == "enum") {
      in = "  return " + type + "(rawValue: Swift.UInt32(value.rawValue))\n";
      out = "  return " + swift + "(rawValue: Swift.Int(value.rawValue))!\n";
    } else if (k == "record") {
      in = "  var result = " + type + "()\n";
      Names scope{Members};
      std::string arguments;
      for (const auto &[label, field] : layout.at(k).object()) {
        auto member = claim(label, scope);
        in += "  result.f_" + label + " = " + toC(field, "value." + quoted(member)) + "\n";
        arguments += (arguments.empty() ? "" : ",") + ("\n    " + argument(member)) + ": " +
                     fromC(field, "value.f_" + label);
      }
      in += "  return result\n";
      out = "  return " + swift + "(" + arguments + ")\n";
    } else if (k == "result") {
      const auto &error = layout.at("error");
      bool direct = nominalError(layout);
      in = "  var result = " + type + "()\n  switch value {\n  case let .success(item):\n" +
           "    result.ok = true\n    result.value = " + toC(layout.at("ok"), "item") +
           "\n  case let .failure(item):\n    result.ok = false\n    result.error = " +
           toC(error, direct ? "item" : "item.value") + "\n  }\n  return result\n";
      auto item = fromC(error, "value.error");
      out = "  return value.ok ? .success(" + fromC(layout.at("ok"), "value.value") +
            ") : .failure(" + (direct ? item : "GraphC.Failure(" + item + ")") + ")\n";
    } else if (k == "variant") {
      return variant(layout, type, swift);
    } else {
      sequence(layout, k, type, in, out);
    }
    function(type, swift, in, out);
  }

  void function(const std::string &type, const std::string &swift, const std::string &in,
                const std::string &out) {
    conversions += "\nfunc _c_" + type + "(_ value: " + swift + ") -> " + type + " {\n" + in +
                   "}\nfunc _s_" + type + "(_ value: " + type + ") -> " + swift + " {\n" +
                   out + "}\n";
  }

  void sequence(const Value &layout, const std::string &k, const std::string &type,
                std::string &in, std::string &out) {
    bool text = k == "string";
    const auto item = text ? Value("u32") : layout.at(k);
    auto count =
        std::to_string(layout.at(text           ? "string"
                                 : k == "array" ? "length"
                                                : "capacity")
                           .integer());
    auto element = cspelling(item);
    in = "  var result = " + type + "()\n";
    if (text)
      in += "  let items = value.unicodeScalars.map { $0.value }\n";
    else
      in += "  let items = value.map { " + toC(item, "$0") + " }\n";
    if (k == "array")
      in += "  guard items.count == " + count +
            " else { Swift.fatalError(\"graphc: expected an array of " + count +
            " elements\") }\n";
    else
      // The C wrapper sees the actual length and reports a capacity guard.
      in += "  result.length = Swift.UInt64(items.count)\n";
    in += "  Swift.withUnsafeMutableBytes(of: &result.items) { bytes in\n"
          "    let target = bytes.assumingMemoryBound(to: " +
          element + ".self)\n    for (i, item) in items.prefix(" + count +
          ").enumerated() { target[i] = item }\n  }\n  return result\n";
    auto elements = "bytes.assumingMemoryBound(to: " + element + ".self).prefix(" +
                    (k == "array" ? count : "Swift.Int(value.length)") + ")";
    out = "  return Swift.withUnsafeBytes(of: value.items) { bytes in\n    ";
    out += text ? "_text(" + elements + ")" : elements + ".map { " + fromC(item, "$0") + " }";
    out += "\n  }\n";
  }

  void variant(const Value &layout, const std::string &type, const std::string &swift) {
    const auto *capacity = layout.find("capacity");
    auto row = capacity ? type + "_row" : type;
    std::string in, out;
    size_t tag = 0;
    Names scope{Members};
    for (const auto &[label, fields] : layout.at("variant").object()) {
      auto number = std::to_string(tag++);
      auto member = claim(label, scope);
      std::string bound, active, children, arguments;
      size_t i = 0;
      out += "  case " + number + ":\n";
      Names labels{Members};
      for (const auto &[field, item] : fields.object()) {
        auto local = "v" + std::to_string(i++);
        bound += (bound.empty() ? "" : ", ") + local;
        arguments +=
            (arguments.empty() ? "" : ", ") + argument(claim(field, labels)) + ": " + local;
        auto path = ".as_" + label + ".f_" + field;
        if (item == "self") {
          children += "    _append_" + type + "(" + local + ", &rows)\n";
          out += "    let " + local + " = _node_" + type + "(rows, &next)\n";
        } else {
          active += "    result" + path + " = " + toC(item, local) + "\n";
          out += "    let " + local + " = " + fromC(item, "value" + path) + "\n";
        }
      }
      in += "  case " + std::string(bound.empty() ? "" : "let ") + "." + quoted(member) +
            (bound.empty() ? "" : "(" + bound + ")") + ":\n    result.tag = " + number +
            "\n" + active;
      if (capacity)
        in += "    rows.append(result)\n" + children;
      out += "    return ." + quoted(member) +
             (arguments.empty() ? "" : "(" + arguments + ")") + "\n";
    }
    in = "  var result = " + row + "()\n  switch value {\n" + in + "  }\n";
    out = "  switch value.tag {\n" + out +
          "  default: Swift.fatalError(\"graphc: invalid variant tag\")\n  }\n";
    if (!capacity)
      return function(type, swift, in + "  return result\n", out);
    // Rows are a preorder walk. A tree beyond the capacity keeps its true
    // root span, so the C wrapper reports a capacity guard.
    auto count = std::to_string(capacity->integer());
    conversions += "\nfunc _append_" + type + "(_ value: " + swift + ", _ rows: inout [" +
                   row + "]) {\n  let start = rows.count\n" + in +
                   "  rows[start].span = Swift.UInt64(rows.count - start)\n}\nfunc _node_" +
                   type + "(_ rows: Swift.UnsafeBufferPointer<" + row +
                   ">, _ next: inout Swift.Int) -> " + swift +
                   " {\n  let value = rows[next]\n  next += 1\n" + out + "}\n";
    function(type, swift,
             "  var rows: [" + row + "] = []\n  _append_" + type +
                 "(value, &rows)\n  var result = " + type +
                 "()\n  Swift.withUnsafeMutableBytes(of: &result.nodes) { bytes in\n"
                 "    let target = bytes.assumingMemoryBound(to: " +
                 row + ".self)\n    for (i, item) in rows.prefix(" + count +
                 ").enumerated() { target[i] = item }\n  }\n  return result\n",
             "  return Swift.withUnsafeBytes(of: value.nodes) { bytes in\n    var next = 0\n"
             "    return _node_" +
                 type + "(bytes.assumingMemoryBound(to: " + row + ".self), &next)\n  }\n");
  }

  // Copy into and out of the arena of one call. No descriptor escapes.
  // ponytail: one runtime dispatch per element, use the bulk transfer calls
  // of graphc_memory.c if megabyte arguments become common.
  void collection(const Value &layout, const std::string &type) {
    auto k = kind(layout);
    const auto &storage = borrowed(k) ? layout.at(k) : layout;
    auto s = kind(storage);
    bool text = s == "text";
    auto item = text ? Value("u32") : s == "bytes" ? Value("u8") : storage.at("vector");
    auto swift = spelling(storage);
    auto items = text ? std::string("value.unicodeScalars.map { $0.value }")
                      : "value.map { " + toC(item, "$0") + " }";
    auto elements =
        "(0..<" + type + "_length(value)).lazy.map { " + type + "_at(value, $0) }";
    conversions +=
        "\nfunc _c_" + type + "(_ value: " + swift +
        ", _ memory: Swift.UnsafeMutablePointer<GCMemory>) -> " + type +
        " {\n  let items = " + items + "\n  var result = " + type +
        "()\n  let error = items.withUnsafeBufferPointer {\n    " + type +
        "_init(memory, $0.baseAddress, Swift.UInt64($0.count), &result)\n  }\n"
        "  guard error == 0 else {\n"
        "    Swift.fatalError(\"graphc: cannot import an argument, guard \\(error)\")\n  }\n"
        "  return result\n}\nfunc _s_" +
        type + "(_ value: " + type + ") -> " + swift + " {\n  return " +
        (text ? "_text(" + elements + ")"
              : "(" + elements + ").map { " + fromC(item, "$0") + " }") +
        "\n}\n";
  }

  void declare(const std::string &type, const std::string &swift) {
    const auto &layout = types.at(type).at("layout");
    auto k = kind(layout);
    auto conformances = std::string("Swift.Hashable, Swift.Sendable") +
                        (errors.contains(type) ? ", Swift.Error" : "");
    auto note = [&](const Value &field, const char *indent) {
      auto text = field == "self" ? std::string() : limit(field);
      return text.empty() ? text : indent + ("/// " + text) + "\n";
    };
    Names scope{Members};
    if (k == "enum") {
      declarations += "  public enum " + swift + ": Swift.Int, Swift.CaseIterable, " +
                      conformances + " {\n";
      for (const auto &label : layout.at(k).array())
        declarations += "    case " + quoted(claim(label.string(), scope)) + "\n";
    } else if (k == "variant") {
      declarations += note(layout, "  ");
      declarations += std::string("  public ") +
                      (layout.find("capacity") ? "indirect " : "") + "enum " + swift + ": " +
                      conformances + " {\n";
      for (const auto &[label, fields] : layout.at(k).object()) {
        std::string values;
        Names labels{Members};
        for (const auto &[field, item] : fields.object()) {
          values += (values.empty() ? "" : ", ") + quoted(claim(field, labels)) + ": " +
                    (item == "self" ? "GraphC." + swift : spelling(item));
          if (auto text = note(item, "    "); !text.empty())
            declarations += "    /// `" + field + "`: " + text.substr(8);
        }
        declarations += "    case " + quoted(claim(label, scope)) +
                        (values.empty() ? "" : "(" + values + ")") + "\n";
      }
    } else {
      std::string parameters, body;
      declarations += "  public struct " + swift + ": " + conformances + " {\n";
      for (const auto &[label, field] : layout.at(k).object()) {
        auto member = quoted(claim(label, scope));
        auto type = spelling(field);
        declarations += note(field, "    ") + "    public var " + member + ": " + type + "\n";
        parameters += (parameters.empty() ? "" : ", ") + member + ": " + type;
        body += "      self." + member + " = " + member + "\n";
      }
      declarations += "\n    public init(" + parameters + ") {\n" + body + "    }\n";
    }
    declarations += "  }\n\n";
  }

  void call(const std::string &label, const std::string &swift, const Value &unit) {
    const auto &signature = unit.at("interface");
    const auto &result = signature.at("result");
    std::set<std::string> effects;
    for (const auto &effect : unit.at("effects").array())
      effects.insert(effect.string());
    bool input = effects.contains("input"), output = effects.contains("output"),
         memory = effects.contains("memory");
    std::string notes, parameters, setup, arguments, finish;
    if (memory)
      arguments = "memory";
    else {
      if (input)
        arguments = "data, size";
      if (output)
        arguments += std::string(input ? ", " : "") + "sink, capacity, written";
    }
    auto add = [](std::string &list, const std::string &item) {
      list += (list.empty() ? "" : ", ") + item;
    };
    size_t i = 0;
    for (const auto &param : signature.at("params").array()) {
      auto a = "a" + std::to_string(i++);
      bool mut = kind(param) == "mut";
      add(parameters, "_ " + a + ": " + (mut ? "inout " : "") + spelling(param));
      if (auto text = limit(param); !text.empty())
        notes += "  /// - Parameter " + a + ": " + text + "\n";
      if (mut) {
        auto c = "c" + a.substr(1);
        setup += "        let " + c + " = " + toC(param, a) + "\n";
        finish += "        " + a + " = " + fromC(param, c) + "\n";
        add(arguments, c);
      } else {
        add(arguments, toC(param, a));
      }
    }
    if (input)
      add(parameters, "input: [Swift.UInt8]");
    if (memory) {
      add(parameters, "memoryBytes: Swift.Int");
      notes += "  /// - Parameter memoryBytes: Arena for this call. Exhausting it is a guard "
               "failure.\n";
    }
    if (output) {
      add(parameters, "outputCapacity: Swift.Int");
      notes += "  /// - Parameter outputCapacity: Exceeding it is a guard failure.\n";
    }
    auto type = spelling(result);
    api += "  /// Public export `" + label + "`, function " + unit.at("id").string() + ".\n" +
           notes + "  public static func " + quoted(swift) + "(" + parameters + ") -> " +
           (output ? "(result: " + type + ", output: [Swift.UInt8])" : type) + " {\n";
    auto value = fromC(result, "C" + std::string(Module) + "." +
                                   unit.at("c_function").string() + "(" + arguments + ")");
    if (!input && !output && !memory) {
      api += "    return " + value + "\n  }\n\n";
      return;
    }
    io = true;
    api += std::string("    let done = _io(") + (input ? "input" : "[]") + ", " +
           (output ? "outputCapacity" : "0") + ") { data, size, sink, capacity, written in\n";
    if (memory) {
      arena = true;
      api += "      _arena(memoryBytes, data, size, sink, capacity, written) { memory in\n" +
             setup + "        let result = " + value + "\n" + finish +
             "        return result\n      }\n";
    } else {
      api += "      " + value + "\n";
    }
    api += std::string("    }\n    return done") + (output ? "" : ".result") + "\n  }\n\n";
  }

  void write() {
    std::map<std::string, const Value *> functions;
    for (size_t i = 1; i < manifest.size(); ++i)
      if (const auto *exports = manifest[i].find("exports"))
        for (const auto &item : exports->array())
          functions.emplace(item.at("name").string(), &manifest[i]);
    if (functions.empty())
      throw Error("bind", "no public exports to bind, declare a graphc.exports/1 module");
    std::map<std::string, std::string> labels;
    for (const auto &[label, unit] : functions) {
      const auto &signature = unit->at("interface");
      for (const auto &param : signature.at("params").array())
        check(param, label, true);
      check(signature.at("result"), label, true);
      labels[label] = claim(label, taken);
    }
    for (bool declared : {true, false})
      for (const auto &[label, unit] : functions) {
        const auto &signature = unit->at("interface");
        size_t i = 0;
        for (const auto &param : signature.at("params").array())
          assign(param, typeName(label) + "Argument" + std::to_string(i++), declared);
        assign(signature.at("result"), typeName(label) + "Result", declared);
      }
    std::map<std::string, std::string> sorted;
    for (const auto &[type, swift] : nominal)
      sorted.emplace(swift, type);
    for (const auto &[swift, type] : sorted)
      declare(type, swift);
    for (const auto &[label, unit] : functions)
      call(label, labels.at(label), *unit);
  }
};

struct Platform {
  std::string name, version, architecture, variant;
  std::string identifier() const {
    return name + "-" + architecture + (variant.empty() ? "" : "-" + variant);
  }
};
std::optional<Platform> platform(std::string_view triple) {
  constexpr std::string_view vendor = "-apple-";
  auto split = triple.find(vendor);
  if (split == triple.npos)
    return {};
  Platform result{.name = {},
                  .version = {},
                  .architecture = std::string(triple.substr(0, split)),
                  .variant = {}};
  auto system = triple.substr(split + vendor.size());
  if (auto dash = system.find('-'); dash != system.npos) {
    result.variant = system.substr(dash + 1);
    system = system.substr(0, dash);
  }
  auto digit = system.find_first_of(Digits);
  if (digit == system.npos)
    return {};
  result.version = system.substr(digit);
  auto name = system.substr(0, digit);
  if (name == "macosx" && result.variant.empty())
    result.name = "macos";
  else if (name == "ios" && (result.variant.empty() || result.variant == "simulator"))
    result.name = "ios";
  else
    return {};
  return result;
}

std::string plist(const Platform &target) {
  auto entry = [](const std::string &key, const std::string &value) {
    return "\t\t\t<key>" + key + "</key>\n\t\t\t<string>" + value + "</string>\n";
  };
  return "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
         "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
         "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
         "<plist version=\"1.0\">\n<dict>\n\t<key>AvailableLibraries</key>\n\t<array>\n"
         "\t\t<dict>\n" +
         entry("BinaryPath", "libgraphc.a") +
         entry("LibraryIdentifier", target.identifier()) +
         entry("LibraryPath", "libgraphc.a") +
         "\t\t\t<key>SupportedArchitectures</key>\n\t\t\t<array>\n\t\t\t\t<string>" +
         target.architecture + "</string>\n\t\t\t</array>\n" +
         entry("SupportedPlatform", target.name) +
         (target.variant.empty() ? "" : entry("SupportedPlatformVariant", target.variant)) +
         "\t\t</dict>\n\t</array>\n"
         "\t<key>CFBundlePackageType</key>\n\t<string>XFWK</string>\n"
         "\t<key>XCFrameworkFormatVersion</key>\n\t<string>1.0</string>\n</dict>\n</plist>\n";
}

constexpr std::string_view Text = R"swift(
func _text<S: Swift.Sequence>(_ scalars: S) -> Swift.String where S.Element == Swift.UInt32 {
  var result = Swift.String.UnicodeScalarView()
  for scalar in scalars { result.append(Swift.Unicode.Scalar(scalar)!) }
  return Swift.String(result)
}
)swift";

constexpr std::string_view IO = R"swift(
func _io<R>(
  _ input: [Swift.UInt8], _ capacity: Swift.Int,
  _ body: (
    Swift.UnsafePointer<Swift.UInt8>?, Swift.UInt64, Swift.UnsafeMutablePointer<Swift.UInt8>?,
    Swift.UInt64, Swift.UnsafeMutablePointer<Swift.UInt64>
  ) -> R
) -> (result: R, output: [Swift.UInt8]) {
  var result: R?
  let output = [Swift.UInt8](unsafeUninitializedCapacity: capacity) { sink, count in
    var written: Swift.UInt64 = 0
    result = input.withUnsafeBufferPointer { data in
      body(
        data.baseAddress, Swift.UInt64(data.count), sink.baseAddress, Swift.UInt64(capacity),
        &written)
    }
    count = Swift.Int(written)
  }
  return (result!, output)
}
)swift";

constexpr std::string_view Arena = R"swift(
// The arena lives for one call. Arguments are copied in and results copied out.
func _arena<R>(
  _ bytes: Swift.Int, _ data: Swift.UnsafePointer<Swift.UInt8>?, _ size: Swift.UInt64,
  _ sink: Swift.UnsafeMutablePointer<Swift.UInt8>?, _ capacity: Swift.UInt64,
  _ written: Swift.UnsafeMutablePointer<Swift.UInt64>,
  _ body: (Swift.UnsafeMutablePointer<GCMemory>) -> R
) -> R {
  let region = Swift.UnsafeMutablePointer<Swift.UInt8>.allocate(capacity: bytes)
  let memory = Swift.UnsafeMutablePointer<GCMemory>.allocate(capacity: 1)
  defer {
    memory.deallocate()
    region.deallocate()
  }
  let error = graphc_init(
    memory, region, Swift.UInt64(bytes), data, size, sink, capacity, written)
  guard error == 0 else { Swift.fatalError("graphc: invalid arena or buffer size") }
  return body(memory)
}
)swift";
} // namespace

Files swift(const Array &manifest, const Files &package) {
  const auto &header = manifest.front();
  const auto &binding = header.at("binding");
  const auto &triple = header.at("target").at("triple").string();
  auto target = platform(triple);
  if (!target)
    throw Error("target", "Swift bindings require an Apple target, " + triple +
                              " has no XCFramework slice");
  Writer writer(manifest);
  writer.write();

  const std::string module(Module), c = "C" + module;
  auto generated = "// Generated by graphc from public interface\n// " +
                   header.at("public_interface").string() +
                   "\n// This file is not covered by graph tests or proofs. Do not edit.\n";
  // One package serves every slice, so declare each minimum version.
  std::map<std::string, std::string> versions;
  for (const auto &name : binding.at("targets").array())
    if (auto slice = platform(name.string()))
      versions[slice->name == "ios" ? "iOS" : "macOS"] = slice->version;
  std::string platforms;
  for (const auto &[name, version] : versions)
    platforms += (platforms.empty() ? "." : ", .") + name + "(\"" + version + "\")";

  Files files;
  files["Package.swift"] =
      "// swift-tools-version: 5.9\n" + generated +
      "import PackageDescription\n\nlet package = Package(\n  name: \"" + module +
      "\",\n  platforms: [" + platforms + "],\n  products: [.library(name: \"" + module +
      "\", targets: [\"" + module +
      "\"])],\n  targets: [\n"
      "    .binaryTarget(name: \"GraphCArchive\", path: \"GraphCArchive.xcframework\"),\n"
      "    .target(name: \"" +
      c + "\", dependencies: [\"GraphCArchive\"]),\n    .target(name: \"" + module +
      "\", dependencies: [\"" + c + "\"]),\n  ],\n  cLanguageStandard: .c11\n)\n";
  files["GraphCArchive.xcframework/Info.plist"] = plist(*target);
  files["GraphCArchive.xcframework/" + target->identifier() + "/libgraphc.a"] =
      package.at("libgraphc.a");
  for (const auto &[name, bytes] : package) {
    if (name.ends_with(".h"))
      files["Sources/" + c + "/include/" + name] = bytes;
    else if (name.ends_with(".c"))
      files["Sources/" + c + "/" + name] = bytes;
  }
  const auto &pin = binding.at("pin").string();
  files["Sources/" + c + "/graphc_interface.c"] =
      generated +
      "// An archive for another interface or frame ABI fails to link here.\n"
      "extern const char " +
      pin + ";\n__attribute__((used)) static const char *const graphc_interface = &" + pin +
      ";\n";
  auto source = generated + "import " + c + "\n\npublic enum GraphC {\n";
  if (writer.failure)
    source +=
        "  /// An error value that is not a record, enum or variant.\n"
        "  public struct Failure<Value: Swift.Hashable & Swift.Sendable>: Swift.Error, "
        "Swift.Hashable {\n    public var value: Value\n\n    public init(_ value: Value) "
        "{\n      self.value = value\n    }\n  }\n\n";
  source += writer.declarations + writer.api;
  source.pop_back(); // Drop the blank line after the last member.
  files["Sources/" + module + "/GraphC.swift"] = source + "}\n";
  auto support = generated + "import " + c + "\n" + writer.conversions;
  if (writer.conversions.find("_text(") != std::string::npos)
    support += Text;
  if (writer.io)
    support += IO;
  if (writer.arena)
    support += Arena;
  files["Sources/" + module + "/Conversions.swift"] = std::move(support);
  // SwiftPM derives a package's identity from its directory name.
  Files result;
  for (auto &[path, bytes] : files)
    result[module + "/" + path] = std::move(bytes);
  return result;
}
} // namespace graphc::bindings
