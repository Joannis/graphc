#include "Device.h"
#include "graphc/Runtime/DeviceProtocol.h"
#include <cstdlib>
#include <memory>

#ifdef GRAPHC_DEVICE_CUDA
#include <cuda.h>
#include <nvrtc.h>
#else
#include <hip/hip_runtime_api.h>
#include <hip/hiprtc.h>
#endif

namespace graphc::device {
namespace {
#ifdef GRAPHC_DEVICE_CUDA
using Program = nvrtcProgram;
using Module = CUmodule;
using Kernel = CUfunction;
using Memory = CUdeviceptr;
constexpr auto unloadModule = cuModuleUnload;
constexpr auto freeMemory = cuMemFree;

std::vector<char> compile(const Batch &batch, const std::string &architecture,
                          Cleanup &cleanup) {
  Owner<Program> program(cleanup, "nvrtcDestroyProgram",
                         [](Program p) { return nvrtcDestroyProgram(&p); });
  check(nvrtcCreateProgram(program.out(), batch.source.c_str(), "graphc.cu", 0, nullptr,
                           nullptr),
        "nvrtcCreateProgram");
  auto option = "--gpu-architecture=" + architecture;
  const char *options[]{option.c_str(), "--fmad=false", "--ftz=false"};
  if (nvrtcCompileProgram(program.get(), 3, options) != NVRTC_SUCCESS) {
    size_t size = 0;
    std::string log;
    if (nvrtcGetProgramLogSize(program.get(), &size) == NVRTC_SUCCESS && size &&
        size <= 16384) {
      log.resize(size);
      if (nvrtcGetProgramLog(program.get(), log.data()) != NVRTC_SUCCESS)
        log.clear();
      else if (log.back() == '\0')
        log.pop_back();
    }
    throw Error("device_compile", "NVRTC compilation failed: " + log);
  }
  size_t size = 0;
  check(nvrtcGetPTXSize(program.get(), &size), "nvrtcGetPTXSize");
  if (!size || size > 16 * 1024 * 1024)
    throw Error("device_compile", "invalid NVRTC PTX size");
  std::vector<char> code(size);
  check(nvrtcGetPTX(program.get(), code.data()), "nvrtcGetPTX");
  return code;
}

struct Driver {
  CUdevice device{};
  Owner<CUcontext> context;
  std::string name, architecture;

  explicit Driver(Cleanup &cleanup)
      : context(cleanup, "cuDevicePrimaryCtxRelease", [this, &cleanup](CUcontext) {
          cleanup.record(cuCtxSetCurrent(nullptr), "cuCtxSetCurrent");
          return cuDevicePrimaryCtxRelease(device);
        }) {
    if (setenv("CUDA_CACHE_DISABLE", "1", 1) != 0)
      throw Error("device", "cannot configure CUDA JIT cache");
    auto status = cuInit(0);
    if (status == CUDA_ERROR_NO_DEVICE)
      throw Error("device_unavailable", "no CUDA device");
    check(status, "cuInit");
    int count = 0;
    check(cuDeviceGetCount(&count), "cuDeviceGetCount");
    if (count < 1)
      throw Error("device_unavailable", "no CUDA device");
    check(cuDeviceGet(&device, 0), "cuDeviceGet");
    char label[256]{};
    check(cuDeviceGetName(label, sizeof(label), device), "cuDeviceGetName");
    label[sizeof(label) - 1] = '\0';
    name = label;
    int major = 0, minor = 0;
    check(cuDeviceGetAttribute(&major, CU_DEVICE_ATTRIBUTE_COMPUTE_CAPABILITY_MAJOR, device),
          "cuDeviceGetAttribute(major)");
    check(cuDeviceGetAttribute(&minor, CU_DEVICE_ATTRIBUTE_COMPUTE_CAPABILITY_MINOR, device),
          "cuDeviceGetAttribute(minor)");
    architecture = "compute_" + std::to_string(major) + std::to_string(minor);
    check(cuDevicePrimaryCtxRetain(context.out(), device), "cuDevicePrimaryCtxRetain");
    check(cuCtxSetCurrent(context.get()), "cuCtxSetCurrent");
  }

  static void load(Module *m, const char *code) {
    check(cuModuleLoadData(m, code), "cuModuleLoadData");
  }
  static Kernel kernel(Module module) {
    Kernel kernel{};
    check(cuModuleGetFunction(&kernel, module, "graphc_map"), "cuModuleGetFunction");
    return kernel;
  }
  static void allocate(Memory *p, size_t bytes) { check(cuMemAlloc(p, bytes), "cuMemAlloc"); }
  static void upload(Memory p, const void *data, size_t bytes) {
    check(cuMemcpyHtoD(p, data, bytes), "cuMemcpyHtoD");
  }
  static void download(void *data, Memory p, size_t bytes) {
    check(cuMemcpyDtoH(data, p, bytes), "cuMemcpyDtoH");
  }
  static void launch(Kernel kernel, unsigned blocks, unsigned group, void **arguments) {
    check(cuLaunchKernel(kernel, blocks, 1, 1, group, 1, 1, 0, nullptr, arguments, nullptr),
          "cuLaunchKernel");
    check(cuCtxSynchronize(), "cuCtxSynchronize");
  }
};
#else
using Program = hiprtcProgram;
using Module = hipModule_t;
using Kernel = hipFunction_t;
using Memory = void *;
constexpr auto unloadModule = hipModuleUnload;
constexpr auto freeMemory = hipFree;

std::vector<char> compile(const Batch &batch, const std::string &architecture,
                          Cleanup &cleanup) {
  Owner<Program> program(cleanup, "hiprtcDestroyProgram",
                         [](Program p) { return hiprtcDestroyProgram(&p); });
  check(hiprtcCreateProgram(program.out(), batch.source.c_str(), "graphc.hip", 0, nullptr,
                            nullptr),
        "hiprtcCreateProgram");
  auto option = "--gpu-architecture=" + architecture;
  const char *options[]{option.c_str(), "-ffp-contract=off"};
  if (hiprtcCompileProgram(program.get(), 2, options) != HIPRTC_SUCCESS) {
    size_t size = 0;
    std::string log;
    if (hiprtcGetProgramLogSize(program.get(), &size) == HIPRTC_SUCCESS && size &&
        size <= 16384) {
      log.resize(size);
      if (hiprtcGetProgramLog(program.get(), log.data()) != HIPRTC_SUCCESS)
        log.clear();
      else if (log.back() == '\0')
        log.pop_back();
    }
    throw Error("device_compile", "HIPRTC compilation failed: " + log);
  }
  size_t size = 0;
  check(hiprtcGetCodeSize(program.get(), &size), "hiprtcGetCodeSize");
  if (!size || size > 16 * 1024 * 1024)
    throw Error("device_compile", "invalid HIPRTC code object size");
  std::vector<char> code(size);
  check(hiprtcGetCode(program.get(), code.data()), "hiprtcGetCode");
  return code;
}

struct Driver {
  std::string name, architecture;

  explicit Driver(Cleanup &) {
    int count = 0;
    auto status = hipGetDeviceCount(&count);
    if (status == hipErrorNoDevice || (status == hipSuccess && count < 1))
      throw Error("device_unavailable", "no ROCm device");
    check(status, "hipGetDeviceCount");
    check(hipSetDevice(0), "hipSetDevice");
    hipDeviceProp_t properties{};
    check(hipGetDeviceProperties(&properties, 0), "hipGetDeviceProperties");
    name = properties.name;
    architecture = properties.gcnArchName;
    if (!architecture.starts_with("gfx"))
      throw Error("device_unavailable", "HIP device is not an AMD GPU");
  }

  static void load(Module *m, const char *code) {
    check(hipModuleLoadData(m, code), "hipModuleLoadData");
  }
  static Kernel kernel(Module module) {
    Kernel kernel{};
    check(hipModuleGetFunction(&kernel, module, "graphc_map"), "hipModuleGetFunction");
    return kernel;
  }
  static void allocate(Memory *p, size_t bytes) { check(hipMalloc(p, bytes), "hipMalloc"); }
  static void upload(Memory p, const void *data, size_t bytes) {
    check(hipMemcpy(p, data, bytes, hipMemcpyHostToDevice), "hipMemcpy(HostToDevice)");
  }
  static void download(void *data, Memory p, size_t bytes) {
    check(hipMemcpy(data, p, bytes, hipMemcpyDeviceToHost), "hipMemcpy(DeviceToHost)");
  }
  static void launch(Kernel kernel, unsigned blocks, unsigned group, void **arguments) {
    check(hipModuleLaunchKernel(kernel, blocks, 1, 1, group, 1, 1, 0, nullptr, arguments,
                                nullptr),
          "hipModuleLaunchKernel");
    check(hipDeviceSynchronize(), "hipDeviceSynchronize");
  }
};
#endif
} // namespace

Result execute(const Batch &batch, Cleanup &cleanup) {
  Driver driver(cleanup);
  auto code = compile(batch, driver.architecture, cleanup);
  Owner<Module> module(cleanup, "unload GPU module", unloadModule);
  driver.load(module.out(), code.data());
  auto kernel = driver.kernel(module.get());
  std::vector<std::unique_ptr<Owner<Memory>>> inputs;
  Owner<Memory> output(cleanup, "free GPU output", freeMemory);
  std::vector<void *> arguments;
  for (const auto &words : batch.inputs) {
    auto input = std::make_unique<Owner<Memory>>(cleanup, "free GPU input", freeMemory);
    auto bytes = words.size() * sizeof(uint32_t);
    driver.allocate(input->out(), bytes);
    driver.upload(input->get(), words.data(), bytes);
    arguments.push_back(input->out());
    inputs.push_back(std::move(input));
  }
  Result result{driver.name + " (" + driver.architecture + ")",
                std::vector<uint32_t>(batch.rows * batch.outputWidth)};
  auto bytes = result.words.size() * sizeof(uint32_t);
  driver.allocate(output.out(), bytes);
  arguments.push_back(output.out());
  auto rows = batch.rows;
  arguments.push_back(&rows);
  constexpr auto group = protocol::DeviceGroup;
  driver.launch(kernel, (rows + group - 1) / group, group, arguments.data());
  driver.download(result.words.data(), output.get(), bytes);
  return result;
}
} // namespace graphc::device
