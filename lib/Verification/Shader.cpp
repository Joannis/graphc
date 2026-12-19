#include "Device.h"
#include <charconv>

namespace graphc::detail::device {
namespace {
// Read only the straight-line kernel subset. Spellings and whitespace
// outside operands and operators are deliberately fixed. This is separate
// from the translator and does not ask it to render a second time.
struct Reader {
  Lane lane;
  std::string_view text;
  bool web;
  std::vector<Cell> bindings;

  bool take(std::string_view token) {
    if (!text.starts_with(token))
      return false;
    text.remove_prefix(token.size());
    return true;
  }
  void expect(std::string_view token) {
    require(take(token), "unexpected shader syntax or interface");
  }
  uint32_t number() {
    uint32_t n;
    auto first = text.data();
    auto [end, error] = std::from_chars(first, first + text.size(), n);
    require(error == std::errc{} && (first + 1 == end || *first != '0'),
            "invalid shader number");
    text.remove_prefix(end - first);
    return n;
  }
  void header() {
    auto output = lane.columns.size();
    require(!web || output <= 7, "WebGPU binding limit");
    if (!web)
      expect("#include <metal_stdlib>\nusing namespace metal;\nkernel void graphc_map(\n");
    for (size_t i = 0; i <= output; ++i) {
      if (web) {
        expect("@group(0) @binding(");
        require(number() == i, "wrong WebGPU binding");
        expect(i == output ? ") var<storage, read_write> buffer"
                           : ") var<storage, read> buffer");
        require(number() == i, "wrong shader buffer");
        expect(": array<u32>;\n");
      } else {
        expect(i == output ? "  device uint *buffer" : "  device const uint *buffer");
        require(number() == i, "wrong shader buffer");
        expect(" [[buffer(");
        require(number() == i, "wrong Metal binding");
        expect(")]],\n");
      }
    }
    if (web) {
      expect("@compute @workgroup_size(64)\nfn graphc_map(@builtin(global_invocation_id) "
             "gid: vec3<u32>) {\n"
             "  let lane = gid.x;\n  if (lane >= arrayLength(&buffer");
      require(number() == output, "padded lane check uses wrong binding");
      expect(") / ");
      require(number() == lane.outputs.size(), "padded lane check uses wrong stride");
      expect("u) { return; }\n");
    } else {
      expect("  uint lane [[thread_position_in_grid]]) {\n");
    }
  }

  Cell atom(unsigned depth = 0) {
    require(depth < 5, "nested shader operand");
    if (take("lane"))
      return lane.index();
    if (take("true"))
      return {Element::Bool, lane.z.bool_val(true)};
    if (take("false"))
      return {Element::Bool, lane.z.bool_val(false)};
    if (take("v")) {
      auto id = number();
      require(id < bindings.size(), "undefined shader variable");
      return bindings[id];
    }
    if (take("buffer")) {
      auto id = number();
      expect("[");
      auto address = atom(depth + 1);
      expect("]");
      return lane.load(id, address);
    }
    if (take(web ? "bitcast<" : "as_type<")) {
      Element type;
      if (take(web ? "i32" : "int"))
        type = Element::Signed;
      else if (take(web ? "f32" : "float"))
        type = Element::Float;
      else {
        expect(web ? "u32" : "uint");
        type = Element::Unsigned;
      }
      expect(">(");
      auto value = atom(depth + 1);
      expect(")");
      return lane.cast(value, type);
    }
    auto value = number();
    expect("u");
    return lane.literal(value);
  }
  Cell expression() {
    if (web && take("select(")) {
      auto no = atom();
      expect(", ");
      auto yes = atom();
      expect(", ");
      auto predicate = atom();
      expect(")");
      return lane.select(predicate, yes, no);
    }
    if (!web && take("(")) {
      auto predicate = atom();
      expect(" ? ");
      auto yes = atom();
      expect(" : ");
      auto no = atom();
      expect(")");
      return lane.select(predicate, yes, no);
    }
    auto left = atom();
    if (!take(" "))
      return left;
    auto end = text.find(' ');
    require(end == 1 || end == 2, "invalid shader operator");
    auto op = text.substr(0, end);
    text.remove_prefix(end + 1);
    auto right = atom();
    return lane.binary(op, left, right);
  }

  LLVMResult read() {
    header();
    while (!take("}\n")) {
      lane.count();
      if (take("  buffer")) {
        auto id = number();
        expect("[");
        auto address = atom();
        expect("] = ");
        if (lane.scalar == Type::F32)
          expect(web ? "bitcast<u32>(" : "as_type<uint>(");
        auto value = atom();
        if (lane.scalar == Type::F32)
          expect(")");
        lane.store(id, address, value);
      } else {
        expect(web ? "  let v" : "  const auto v");
        require(number() == bindings.size(), "nonsequential shader binding");
        expect(" = ");
        bindings.push_back(expression());
      }
      expect(";\n");
    }
    require(text.empty(), "extra shader code");
    return lane.finish();
  }
};
} // namespace

LLVMResult evaluateShader(symbolic::Inputs &frame, const Signature &sig,
                          std::string_view source, bool web) {
  return Reader{Lane{frame, sig, web ? "wgsl" : "metal"}, source, web, {}}.read();
}
} // namespace graphc::detail::device
