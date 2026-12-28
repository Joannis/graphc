#include "Device.h"
#include "graphc/Semantics/Function.h"
#ifdef GRAPHC_QNN_CONFIGURED
#include "QnnConfig.h"
#endif
#include <HTP/QnnHtpCommon.h>
#include <QnnInterface.h>
#include <QnnOpDef.h>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <dlfcn.h>

namespace graphc::device {
namespace {
struct Instruction {
  enum Kind { Input, Constant, Add, Subtract, Multiply } kind;
  uint32_t first, second = 0;
  bool arithmetic() const { return kind == Add || kind == Subtract || kind == Multiply; }
};

struct Recipe {
  std::vector<Instruction> instructions;
  uint32_t output = 0;
};

std::string_view take(std::string_view &text, char delimiter) {
  auto end = text.find(delimiter);
  auto token = text.substr(0, end);
  text.remove_prefix(end == std::string_view::npos ? text.size() : end + 1);
  return token;
}

uint32_t number(std::string_view token) {
  uint32_t result = 0;
  auto *end = token.data() + token.size();
  auto parsed = std::from_chars(token.data(), end, result);
  if (parsed.ec != std::errc{} || parsed.ptr != end)
    throw Error("protocol", "invalid QNN operand");
  return result;
}

Recipe parse(const Batch &batch) {
  std::string_view source = batch.source;
  if (take(source, '\n') != "graphc.qnn/1")
    throw Error("protocol", "unsupported QNN recipe");
  Recipe recipe;
  while (!source.empty()) {
    auto line = take(source, '\n');
    auto opcode = take(line, ' ');
    auto first = number(take(line, ' '));
    auto count = recipe.instructions.size();
    if (opcode == "output") {
      if (!line.empty() || !source.empty() || first >= count ||
          !recipe.instructions[first].arithmetic())
        throw Error("protocol", "invalid QNN output");
      recipe.output = first;
      return recipe;
    }
    if (count >= MaxExpressionOperations)
      throw Error("protocol", "too many QNN instructions");
    if (opcode == "input" || opcode == "constant") {
      auto input = opcode == "input";
      if (!line.empty() || (input && first >= batch.inputs.size()) ||
          (!input && !std::isfinite(std::bit_cast<float>(first))))
        throw Error("protocol", "invalid QNN input or constant");
      recipe.instructions.push_back(
          {input ? Instruction::Input : Instruction::Constant, first});
      continue;
    }
    auto second = number(line);
    if ((opcode != "add" && opcode != "sub" && opcode != "mul") || first >= count ||
        second >= count)
      throw Error("protocol", "invalid QNN arithmetic instruction");
    auto kind = opcode == "add"   ? Instruction::Add
                : opcode == "sub" ? Instruction::Subtract
                                  : Instruction::Multiply;
    recipe.instructions.push_back({kind, first, second});
  }
  throw Error("protocol", "missing QNN output");
}

const QNN_INTERFACE_VER_TYPE &interface(void *library) {
  auto get = reinterpret_cast<decltype(&QnnInterface_getProviders)>(
      dlsym(library, "QnnInterface_getProviders"));
  if (!get)
    throw Error("device_unavailable", "QNN HTP provider entry is missing");
  const QnnInterface_t **providers = nullptr;
  uint32_t count = 0;
  check(get(&providers, &count), "QnnInterface_getProviders");
  if (providers && count <= 64)
    for (uint32_t i = 0; i < count; ++i) {
      auto *provider = providers[i];
      if (!provider || provider->backendId != QNN_BACKEND_ID_HTP ||
          provider->apiVersion.coreApiVersion.major != QNN_API_VERSION_MAJOR ||
          provider->apiVersion.coreApiVersion.minor < QNN_API_VERSION_MINOR)
        continue;
      auto &api = provider->QNN_INTERFACE_VER_NAME;
      if (api.backendCreate && api.backendFree && api.deviceCreate && api.deviceFree &&
          api.contextCreate && api.contextFree && api.graphCreate && api.graphAddNode &&
          api.graphFinalize && api.graphExecute && api.tensorCreateGraphTensor)
        return api;
    }
  throw Error("device_unavailable", "no compatible QNN HTP API provider");
}

struct Tensor {
  std::string name;
  std::array<uint32_t, 4> shape{1, 1, 1, 1};
  Qnn_Tensor_t value = QNN_TENSOR_INIT;
  float constant = 0;

  void create(const QNN_INTERFACE_VER_TYPE &api, Qnn_GraphHandle_t graph, size_t index,
              uint32_t rows, Qnn_TensorType_t type) {
    name = "tensor_" + std::to_string(index);
    shape.back() = rows;
    auto &data = value.v1;
    data.name = name.c_str();
    data.type = type;
    data.dataType = QNN_DATATYPE_FLOAT_32;
    data.rank = shape.size();
    data.dimensions = shape.data();
    data.memType = QNN_TENSORMEMTYPE_RAW;
    if (type == QNN_TENSOR_TYPE_STATIC)
      data.clientBuf = {&constant, sizeof(constant)};
    check(api.tensorCreateGraphTensor(graph, &value), "QnnTensor_createGraphTensor");
  }
};

void addNode(const QNN_INTERFACE_VER_TYPE &api, Qnn_GraphHandle_t graph,
             const Instruction &instruction, size_t index, std::vector<Tensor> &tensors) {
  auto name = "op_" + std::to_string(index);
  std::array args{tensors[instruction.first].value, tensors[instruction.second].value};
  Qnn_OpConfig_t config = QNN_OPCONFIG_INIT;
  auto &node = config.v1;
  node.name = name.c_str();
  node.packageName = QNN_OP_PACKAGE_NAME_QTI_AISW;
  node.typeName = instruction.kind == Instruction::Add        ? QNN_OP_ELEMENT_WISE_ADD
                  : instruction.kind == Instruction::Subtract ? QNN_OP_ELEMENT_WISE_SUBTRACT
                                                              : QNN_OP_ELEMENT_WISE_MULTIPLY;
  node.numOfInputs = args.size();
  node.inputTensors = args.data();
  node.numOfOutputs = 1;
  node.outputTensors = &tensors[index].value;
  check(api.graphAddNode(graph, config), "QnnGraph_addNode");
}

Qnn_ClientBuffer_t raw(std::vector<float> &values) {
  return {values.data(), static_cast<uint32_t>(values.size() * sizeof(float))};
}
} // namespace

Result execute(const Batch &batch, Cleanup &cleanup) {
  auto recipe = parse(batch);
  auto &instructions = recipe.instructions;
  std::vector<bool> live(instructions.size());
  live[recipe.output] = true;
  for (size_t i = instructions.size(); i-- > 0;)
    if (live[i] && instructions[i].arithmetic()) {
      live[instructions[i].first] = true;
      live[instructions[i].second] = true;
    }

#ifdef GRAPHC_QNN_DSP_PATH
  if (setenv("ADSP_LIBRARY_PATH", GRAPHC_QNN_DSP_PATH, 1) != 0)
    throw Error("device_unavailable", "cannot configure the QNN DSP library path");
#endif
  Owner<void *> library(cleanup, "dlclose QNN HTP", dlclose);
  *library.out() = dlopen("libQnnHtp.so", RTLD_NOW | RTLD_LOCAL);
  if (!library.get()) {
    const char *reason = dlerror();
    throw Error("device_unavailable", reason ? reason : "cannot load QNN HTP");
  }
  auto &api = interface(library.get());
  std::vector<Tensor> tensors(instructions.size());
  std::vector<std::vector<float>> values(batch.inputs.size());
  std::vector<float> output(batch.rows);
  Owner<Qnn_BackendHandle_t> backend(cleanup, "QnnBackend_free", api.backendFree);
  check(api.backendCreate(nullptr, nullptr, backend.out()), "QnnBackend_create");
  Owner<Qnn_DeviceHandle_t> device(cleanup, "QnnDevice_free", api.deviceFree);
  if (api.deviceCreate(nullptr, nullptr, device.out()) != QNN_SUCCESS)
    throw Error("device_unavailable", "QNN HTP device creation failed");
  Owner<Qnn_ContextHandle_t> context(
      cleanup, "QnnContext_free",
      [&](Qnn_ContextHandle_t handle) { return api.contextFree(handle, nullptr); });
  check(api.contextCreate(backend.get(), device.get(), nullptr, context.out()),
        "QnnContext_create");
  Qnn_GraphHandle_t graph{};
  check(api.graphCreate(context.get(), "graphc_map", nullptr, &graph), "QnnGraph_create");

  std::vector<Qnn_Tensor_t> inputs;
  for (size_t i = 0; i < instructions.size(); ++i) {
    if (!live[i])
      continue;
    auto &op = instructions[i];
    auto &tensor = tensors[i];
    if (op.kind == Instruction::Input) {
      tensor.create(api, graph, i, batch.rows, QNN_TENSOR_TYPE_APP_WRITE);
      auto &column = values[op.first];
      if (column.empty())
        for (auto bits : batch.inputs[op.first])
          column.push_back(std::bit_cast<float>(bits));
      auto input = tensor.value;
      input.v1.clientBuf = raw(column);
      inputs.push_back(input);
    } else if (op.kind == Instruction::Constant) {
      tensor.constant = std::bit_cast<float>(op.first);
      tensor.create(api, graph, i, 1, QNN_TENSOR_TYPE_STATIC);
    } else {
      auto kind = i == recipe.output ? QNN_TENSOR_TYPE_APP_READ : QNN_TENSOR_TYPE_NATIVE;
      tensor.create(api, graph, i, batch.rows, kind);
      addNode(api, graph, op, i, tensors);
    }
  }
  if (inputs.empty())
    throw Error("accelerator", "QNN requires at least one runtime input");
  check(api.graphFinalize(graph, nullptr, nullptr), "QnnGraph_finalize");
  auto resultTensor = tensors[recipe.output].value;
  resultTensor.v1.clientBuf = raw(output);
  check(api.graphExecute(graph, inputs.data(), static_cast<uint32_t>(inputs.size()),
                         &resultTensor, 1, nullptr, nullptr),
        "QnnGraph_execute");
  Result result{"Qualcomm Hexagon (QNN HTP)", {}};
  result.words.reserve(output.size());
  for (auto number : output)
    result.words.push_back(std::bit_cast<uint32_t>(number));
  return result;
}
} // namespace graphc::device
