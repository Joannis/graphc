#include "Device.h"
#include "graphc/Runtime/DeviceProtocol.h"
#define CL_TARGET_OPENCL_VERSION 120
#ifdef __APPLE__
#define CL_SILENCE_DEPRECATION
#include <OpenCL/opencl.h>
#else
#include <CL/cl.h>
#endif
#include <algorithm>
#include <memory>

namespace graphc::device {
namespace {
std::string info(cl_device_id device, cl_device_info key) {
  size_t size = 0;
  check(clGetDeviceInfo(device, key, 0, nullptr, &size), "clGetDeviceInfo");
  if (size == 0 || size > 4096)
    throw Error("device", "invalid OpenCL device string");
  std::string result(size, '\0');
  check(clGetDeviceInfo(device, key, size, result.data(), nullptr), "clGetDeviceInfo");
  result.resize(result.find('\0') == std::string::npos ? size : result.find('\0'));
  return result;
}

cl_device_id findDevice() {
  cl_uint count = 0;
  auto status = clGetPlatformIDs(0, nullptr, &count);
  // CL_PLATFORM_NOT_FOUND_KHR is defined by the ICD extension.
  if (status == -1001 || (status == CL_SUCCESS && !count))
    throw Error("device_unavailable", "no OpenCL platforms");
  check(status, "clGetPlatformIDs");
  if (count > 64)
    throw Error("device", "too many OpenCL platforms");
  std::vector<cl_platform_id> platforms(count);
  check(clGetPlatformIDs(count, platforms.data(), nullptr), "clGetPlatformIDs");
  for (auto platform : platforms) {
    status = clGetDeviceIDs(platform, CL_DEVICE_TYPE_GPU, 0, nullptr, &count);
    if (status == CL_DEVICE_NOT_FOUND)
      continue;
    check(status, "clGetDeviceIDs");
    if (count > 64)
      throw Error("device", "too many OpenCL GPU devices");
    std::vector<cl_device_id> devices(count);
    check(clGetDeviceIDs(platform, CL_DEVICE_TYPE_GPU, count, devices.data(), nullptr),
          "clGetDeviceIDs");
    for (auto device : devices) {
      auto name = info(device, CL_DEVICE_NAME);
      auto vendor = info(device, CL_DEVICE_VENDOR);
      if (name.find("Adreno") != std::string::npos ||
          vendor.find("QUALCOMM") != std::string::npos ||
          vendor.find("Qualcomm") != std::string::npos)
        return device;
    }
  }
  throw Error("device_unavailable", "no Adreno OpenCL GPU");
}

std::string buildLog(cl_program program, cl_device_id device) {
  size_t size = 0;
  if (clGetProgramBuildInfo(program, device, CL_PROGRAM_BUILD_LOG, 0, nullptr, &size) !=
          CL_SUCCESS ||
      !size || size > 16384)
    return {};
  std::string log(size, '\0');
  if (clGetProgramBuildInfo(program, device, CL_PROGRAM_BUILD_LOG, size, log.data(),
                            nullptr) != CL_SUCCESS)
    return {};
  if (log.back() == '\0')
    log.pop_back();
  return log;
}
} // namespace

Result execute(const Batch &batch, Cleanup &cleanup) {
  auto device = findDevice();
  cl_int status = 0;
  Owner<cl_context> context(cleanup, "clReleaseContext", clReleaseContext);
  *context.out() = clCreateContext(nullptr, 1, &device, nullptr, nullptr, &status);
  check(status, "clCreateContext");
  Owner<cl_command_queue> queue(cleanup, "clReleaseCommandQueue", clReleaseCommandQueue);
  *queue.out() = clCreateCommandQueue(context.get(), device, 0, &status);
  check(status, "clCreateCommandQueue");
  auto *source = batch.source.c_str();
  auto size = batch.source.size();
  Owner<cl_program> program(cleanup, "clReleaseProgram", clReleaseProgram);
  *program.out() = clCreateProgramWithSource(context.get(), 1, &source, &size, &status);
  check(status, "clCreateProgramWithSource");
  status = clBuildProgram(program.get(), 1, &device, "-cl-std=CL1.2", nullptr, nullptr);
  if (status != CL_SUCCESS)
    throw Error("device_compile",
                "Adreno OpenCL compilation failed: " + buildLog(program.get(), device));
  Owner<cl_kernel> kernel(cleanup, "clReleaseKernel", clReleaseKernel);
  *kernel.out() = clCreateKernel(program.get(), "graphc_map", &status);
  check(status, "clCreateKernel");

  std::vector<std::unique_ptr<Owner<cl_mem>>> inputs;
  Owner<cl_mem> output(cleanup, "clReleaseMemObject", clReleaseMemObject);
  for (const auto &words : batch.inputs) {
    auto input =
        std::make_unique<Owner<cl_mem>>(cleanup, "clReleaseMemObject", clReleaseMemObject);
    *input->out() = clCreateBuffer(context.get(), CL_MEM_READ_ONLY | CL_MEM_COPY_HOST_PTR,
                                   words.size() * sizeof(uint32_t),
                                   const_cast<uint32_t *>(words.data()), &status);
    check(status, "clCreateBuffer(input)");
    check(clSetKernelArg(kernel.get(), static_cast<cl_uint>(inputs.size()), sizeof(cl_mem),
                         input->out()),
          "clSetKernelArg(input)");
    inputs.push_back(std::move(input));
  }
  Result result{info(device, CL_DEVICE_NAME),
                std::vector<uint32_t>(batch.rows * batch.outputWidth)};
  auto bytes = result.words.size() * sizeof(uint32_t);
  *output.out() = clCreateBuffer(context.get(), CL_MEM_WRITE_ONLY, bytes, nullptr, &status);
  check(status, "clCreateBuffer(output)");
  auto arity = static_cast<cl_uint>(inputs.size());
  check(clSetKernelArg(kernel.get(), arity, sizeof(cl_mem), output.out()),
        "clSetKernelArg(output)");
  check(clSetKernelArg(kernel.get(), arity + 1, sizeof(batch.rows), &batch.rows),
        "clSetKernelArg(rows)");
  size_t group = protocol::DeviceGroup;
  size_t threads = ((batch.rows + group - 1) / group) * group;
  check(clEnqueueNDRangeKernel(queue.get(), kernel.get(), 1, nullptr, &threads, &group, 0,
                               nullptr, nullptr),
        "clEnqueueNDRangeKernel");
  check(clEnqueueReadBuffer(queue.get(), output.get(), CL_TRUE, 0, bytes, result.words.data(),
                            0, nullptr, nullptr),
        "clEnqueueReadBuffer");
  return result;
}
} // namespace graphc::device
