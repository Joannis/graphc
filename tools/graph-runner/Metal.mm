#include "graphc/Runtime/Protocol.h"
#include "graphc/Semantics/Function.h"
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <algorithm>
#include <csignal>

using namespace graphc;

namespace {
void require(bool ok, const char *reason) {
  if (!ok)
    throw Error("accelerator", reason);
}
} // namespace

// This entry point exists only in graph-runner. Device compilation and
// command submission never load a graphics driver into an authoring process.
Value executeMetal(const Value &request) {
  @autoreleasepool {
    auto &source = request.at("source").string();
    auto &columns = request.at("columns").array();
    require(!source.empty() && source.size() <= 512 * 1024 && !columns.empty() &&
                columns.size() <= MaxParameters,
            "invalid Metal program or arity");
    auto count = request.at("threads").unsignedInteger();
    auto resultWidth = request.at("output_words").unsignedInteger();
    auto &widths = request.at("input_words").array();
    bool grid = request.at("format") == protocol::MetalGrid;
    require(count > 0 && count <= (grid ? protocol::MaxGrid : protocol::MaxCases) &&
                widths.size() == columns.size() && resultWidth > 0 &&
                resultWidth <= (grid ? 1 : MaxSlots),
            "invalid Metal grid size");
    size_t available = MaxSlots;
    for (size_t i = 0; i < columns.size(); ++i) {
      auto n = widths[i].unsignedInteger();
      require(n > 0 && (!grid || n == 1) && n <= available &&
                  columns[i].array().size() == count * n,
              "inconsistent Metal grid");
      available -= n;
    }
    std::vector<std::vector<uint32_t>> words;
    for (auto &column : columns) {
      auto &values = words.emplace_back();
      for (auto &raw : column.array()) {
        auto bits = raw.unsignedInteger();
        require(bits <= UINT32_MAX, "invalid Metal word");
        values.push_back(static_cast<uint32_t>(bits));
      }
    }
    // The Metal driver tries to populate optional file caches. Keep the
    // worker's zero file-size limit and let those writes fail with EFBIG.
    if (std::signal(SIGXFSZ, SIG_IGN) == SIG_ERR)
      throw Error("isolation", "cannot configure Metal file limit handling");
    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    if (!device)
      throw Error("device_unavailable", "no Metal device");
    NSString *code = [[NSString alloc] initWithBytes:source.data()
                                              length:source.size()
                                            encoding:NSUTF8StringEncoding];
    require(code != nil, "invalid Metal source encoding");
    MTLCompileOptions *options = [MTLCompileOptions new];
#if __MAC_OS_X_VERSION_MAX_ALLOWED >= 150000
    if (@available(macOS 15.0, *))
      options.mathMode = MTLMathModeSafe;
    else
#endif
    {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
      options.fastMathEnabled = NO;
#pragma clang diagnostic pop
    }
    NSError *error = nil;
    id<MTLLibrary> library = [device newLibraryWithSource:code options:options error:&error];
    if (!library)
      throw Error("accelerator",
                  error ? error.localizedDescription.UTF8String : "Metal compilation failed");
    id<MTLFunction> kernel = [library newFunctionWithName:@"graphc_map"];
    require(kernel != nil, "missing Metal entry");
    id<MTLComputePipelineState> pipeline =
        [device newComputePipelineStateWithFunction:kernel error:&error];
    require(pipeline != nil, "cannot specialize Metal pipeline");
    id<MTLCommandQueue> queue = [device newCommandQueue];
    id<MTLCommandBuffer> command = [queue commandBuffer];
    id<MTLComputeCommandEncoder> encoder = [command computeCommandEncoder];
    require(encoder != nil, "cannot encode Metal dispatch");
    [encoder setComputePipelineState:pipeline];
    auto resultCount = count * resultWidth;
    for (size_t i = 0; i < words.size(); ++i) {
      id<MTLBuffer> buffer = [device newBufferWithBytes:words[i].data()
                                                 length:words[i].size() * sizeof(uint32_t)
                                                options:MTLResourceStorageModeShared];
      require(buffer != nil, "cannot allocate Metal input");
      [encoder setBuffer:buffer offset:0 atIndex:i];
    }
    id<MTLBuffer> output = [device newBufferWithLength:resultCount * sizeof(uint32_t)
                                               options:MTLResourceStorageModeShared];
    require(output != nil, "cannot allocate Metal result");
    [encoder setBuffer:output offset:0 atIndex:words.size()];
    auto width = std::min<NSUInteger>(count, pipeline.maxTotalThreadsPerThreadgroup);
    // Uniform dispatch keeps even older devices in bounds.
    while (width > 1 && count % width)
      --width;
    require(width != 0, "invalid Metal threadgroup limit");
    [encoder dispatchThreadgroups:MTLSizeMake(count / width, 1, 1)
            threadsPerThreadgroup:MTLSizeMake(width, 1, 1)];
    [encoder endEncoding];
    [command commit];
    [command waitUntilCompleted];
    require(command.status == MTLCommandBufferStatusCompleted, "Metal dispatch failed");
    Array results;
    auto values = static_cast<const uint32_t *>(output.contents);
    for (size_t i = 0; i < resultCount; ++i)
      results.emplace_back(values[i]);
    return Object{{"format", request.at("format")},
                  {"device", device.name.UTF8String},
                  {"threads", count},
                  {"group", uint64_t(width)},
                  {"words", std::move(results)}};
  }
}
