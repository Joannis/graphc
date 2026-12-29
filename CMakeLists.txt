cmake_minimum_required(VERSION 3.25)
project(GraphC VERSION 0.2.0 LANGUAGES C CXX)

# AppleClang 17 (Xcode 16.4) can miscompile recursive Value construction and
# copying at -O3, even in a program linked only to the macOS system libc++.
# Fail at configure time instead of producing a crashing Release executable.
if(APPLE AND CMAKE_CXX_COMPILER_ID STREQUAL "AppleClang" AND
    CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL "17" AND
    CMAKE_CXX_COMPILER_VERSION VERSION_LESS "18")
  message(FATAL_ERROR
    "AppleClang 17 is incompatible with GraphC recursive values. Use the Clang "
    "compiler from the pinned LLVM 22.1.8 toolchain in a fresh build directory; "
    "see README.md for macOS configure instructions.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
option(GRAPHC_SANITIZE "Instrument GraphC with ASan and UBSan" OFF)
set(graphc_filter_default OFF)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|aarch64)$")
  set(graphc_filter_default ON)
endif()
option(GRAPHC_SECCOMP "Require the Linux post-link syscall filter in the execution worker"
  ${graphc_filter_default})
if(GRAPHC_SECCOMP AND NOT graphc_filter_default)
  message(FATAL_ERROR "GRAPHC_SECCOMP requires Linux x86-64 or AArch64")
endif()
include(CTest)
include(GNUInstallDirs)
include(cmake/Dependencies.cmake)

add_library(graphc_options INTERFACE)
target_compile_features(graphc_options INTERFACE cxx_std_20)
target_include_directories(graphc_options INTERFACE
  "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>"
  "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>")
target_compile_options(graphc_options INTERFACE
  "$<BUILD_INTERFACE:-Wall;-Wextra;-Wpedantic;-Werror=return-type>")
if(GRAPHC_SANITIZE)
  target_compile_options(graphc_options INTERFACE -fno-omit-frame-pointer -fsanitize=address,undefined)
  target_link_options(graphc_options INTERFACE -fsanitize=address,undefined)
endif()

add_library(graphc_graph
  lib/Graph/Archive.cpp
  lib/Graph/Database.cpp
  lib/Graph/Expressions.cpp
  lib/Graph/Graph.cpp
  lib/Graph/Journal.cpp
  lib/Graph/Pages.cpp
  lib/Graph/Search.cpp
  lib/Graph/Store.cpp
  lib/Graph/Identity.cpp
  lib/Graph/Value.cpp)
target_link_libraries(graphc_graph PUBLIC graphc_options PRIVATE GraphC::LLVM SQLite::SQLite3)

find_package(Threads REQUIRED)
add_library(graphc_query lib/Query/Query.cpp lib/Query/Cache.cpp lib/Query/Index.cpp lib/Query/Parallel.cpp)
target_link_libraries(graphc_query PUBLIC graphc_graph PRIVATE SQLite::SQLite3 Threads::Threads)

add_library(graphc_exchange lib/Cache/Attestation.cpp lib/Cache/Exchange.cpp lib/Cache/Directory.cpp lib/Cache/Signing.cpp)
target_link_libraries(graphc_exchange PUBLIC graphc_query PRIVATE SQLite::SQLite3 GraphC::Sodium)

add_library(graphc_semantics lib/Semantics/Type.cpp lib/Semantics/Collections.cpp lib/Semantics/Function.cpp
  lib/Semantics/Check.cpp lib/Semantics/Failures.cpp lib/Semantics/Ownership.cpp lib/Semantics/Functions.cpp lib/Semantics/Module.cpp
  lib/Semantics/Flow.cpp lib/Semantics/Tasks.cpp)
target_link_libraries(graphc_semantics PUBLIC graphc_query PRIVATE GraphC::LLVM)

add_subdirectory(include/graphc/Dialect/Semantic)
add_library(graphc_dialect lib/Dialect/Semantic/Sem.cpp)
add_dependencies(graphc_dialect GraphCSemIncGen)
target_include_directories(graphc_dialect SYSTEM PUBLIC "$<BUILD_INTERFACE:${PROJECT_BINARY_DIR}/include>")
target_link_libraries(graphc_dialect PUBLIC GraphC::MLIR graphc_graph)

add_library(graphc_abi lib/Lowering/ABI.cpp)
target_link_libraries(graphc_abi PUBLIC graphc_graph)
add_library(graphc_compiler lib/Lowering/Tensor.cpp lib/Lowering/Accelerator.cpp lib/Lowering/Materialize.cpp lib/Lowering/Lower.cpp
  lib/Lowering/Codegen.cpp lib/Lowering/FrameSIMD.cpp lib/Lowering/WebAssembly.cpp lib/Lowering/Units.cpp lib/Lowering/Catalog.cpp)
target_link_libraries(graphc_compiler PUBLIC graphc_semantics graphc_abi PRIVATE graphc_dialect)
add_dependencies(graphc_compiler GraphCSemIncGen)

set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
  lib/Runtime/Browser.mjs lib/Runtime/BrowserGPU.mjs lib/Runtime/BrowserTensor.mjs lib/Runtime/Browser.html lib/Runtime/BrowserWorker.mjs
  include/graphc/Semantics/Storage.h lib/Runtime/Memory.h lib/Runtime/Memory.c
  lib/Runtime/TaskRuntime.h lib/Runtime/Tasks.c lib/Runtime/TaskCommand.c
  lib/Runtime/MemoryCommand.c lib/Runtime/Net.c lib/Runtime/Service.c lib/Runtime/Scheduler.c
  include/graphc/Runtime/NativeBinding.h lib/Runtime/Native.c lib/Runtime/NativeRecord.c
  include/graphc/Runtime/NativeOptions.h include/graphc/Runtime/Transport.h lib/Runtime/NativeOptions.c
  lib/Runtime/Guard.c lib/Runtime/Command.c lib/Runtime/Frame.c lib/Runtime/FrameCommand.c)
file(READ include/graphc/Semantics/Storage.h GRAPHC_STORAGE_H)
file(READ lib/Runtime/Memory.h GRAPHC_MEMORY_H)
file(READ lib/Runtime/Memory.c GRAPHC_MEMORY_C)
file(READ lib/Runtime/MemoryCommand.c GRAPHC_MEMORY_COMMAND_C)
file(READ lib/Runtime/Net.c GRAPHC_NET_C)
file(READ lib/Runtime/Service.c GRAPHC_SERVICE_C)
file(READ lib/Runtime/Scheduler.c GRAPHC_SCHEDULER_C)
file(READ include/graphc/Runtime/NativeBinding.h GRAPHC_NATIVE_H)
file(READ lib/Runtime/Native.c GRAPHC_NATIVE_C)
file(READ lib/Runtime/NativeRecord.c GRAPHC_NATIVE_RECORD_C)
file(READ include/graphc/Runtime/NativeOptions.h GRAPHC_NATIVE_OPTIONS_H)
file(READ include/graphc/Runtime/Transport.h GRAPHC_TRANSPORT_H)
file(READ lib/Runtime/NativeOptions.c GRAPHC_NATIVE_OPTIONS_C)
file(READ lib/Runtime/TaskRuntime.h GRAPHC_TASK_H)
file(READ lib/Runtime/Tasks.c GRAPHC_TASK_C)
file(READ lib/Runtime/TaskCommand.c GRAPHC_TASK_COMMAND_C)
file(READ lib/Runtime/Guard.c GRAPHC_GUARD_C)
file(READ lib/Runtime/Command.c GRAPHC_COMMAND_C)
file(READ lib/Runtime/Frame.c GRAPHC_FRAME_C)
file(READ lib/Runtime/FrameCommand.c GRAPHC_FRAME_COMMAND_C)
file(READ lib/Runtime/Browser.mjs GRAPHC_BROWSER_JS)
file(READ lib/Runtime/BrowserGPU.mjs GRAPHC_BROWSER_GPU)
file(READ lib/Runtime/BrowserTensor.mjs GRAPHC_BROWSER_TENSOR)
string(APPEND GRAPHC_BROWSER_JS "\n${GRAPHC_BROWSER_GPU}\n${GRAPHC_BROWSER_TENSOR}")
file(READ lib/Runtime/Browser.html GRAPHC_BROWSER_HTML)
file(READ lib/Runtime/BrowserWorker.mjs GRAPHC_BROWSER_WORKER)
configure_file(cmake/Hosts.h.in generated/Hosts.h @ONLY)
add_library(graphc_wire lib/API/JSON.cpp lib/API/Parse.cpp)
target_link_libraries(graphc_wire PUBLIC graphc_graph PRIVATE GraphC::LLVM)
# Generators see the library manifest only, never the graph or the compiler.
add_library(graphc_bindings lib/Bindings/Bindings.cpp lib/Bindings/Swift.cpp)
target_link_libraries(graphc_bindings PUBLIC graphc_graph PRIVATE graphc_wire)
add_library(graphc_runtime lib/Runtime/Tensor.cpp lib/Runtime/Accelerator.cpp lib/Runtime/Input.cpp lib/Runtime/Output.cpp lib/Runtime/Fixture.cpp
  lib/Runtime/Capabilities.cpp lib/Runtime/Broker.cpp lib/Runtime/Process.cpp
  lib/Runtime/AsyncPlan.cpp lib/Runtime/Async.cpp lib/Runtime/Runner.cpp lib/Runtime/Stream.cpp lib/Runtime/Reply.cpp lib/Runtime/Executable.cpp lib/Runtime/Hosts.cpp
  lib/Runtime/Library.cpp lib/Runtime/Interface.cpp)
target_include_directories(graphc_runtime PRIVATE "${PROJECT_BINARY_DIR}/generated")
if(GRAPHC_WASM_LD)
  file(SHA256 "${GRAPHC_WASM_LD}" wasm_linker_identity)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${GRAPHC_WASM_LD}")
  target_compile_definitions(graphc_runtime PRIVATE GRAPHC_WASM_LD="${GRAPHC_WASM_LD}"
    GRAPHC_WASM_LD_ID="${wasm_linker_identity}")
endif()
target_link_libraries(graphc_runtime PUBLIC graphc_compiler PRIVATE graphc_wire GraphC::LLVM)
add_library(graphc_memory STATIC lib/Runtime/Memory.c)
target_link_libraries(graphc_memory PRIVATE graphc_options)
set_target_properties(graphc_memory PROPERTIES C_STANDARD 11 C_EXTENSIONS OFF)
add_executable(graph-runner tools/graph-runner/main.cpp tools/graph-runner/Filter.cpp lib/Runtime/Tasks.c)
target_link_libraries(graph-runner PRIVATE graphc_memory)
target_link_libraries(graph-runner PRIVATE graphc_abi GraphC::LLVM)
if(APPLE)
  enable_language(OBJCXX)
  target_sources(graph-runner PRIVATE tools/graph-runner/Metal.mm)
  set_source_files_properties(tools/graph-runner/Metal.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
  set_target_properties(graph-runner PROPERTIES OBJCXX_STANDARD 20 OBJCXX_STANDARD_REQUIRED ON)
  target_link_libraries(graph-runner PRIVATE "-framework Metal" "-framework Foundation")
endif()
if(GRAPHC_SECCOMP)
  target_compile_definitions(graph-runner PRIVATE GRAPHC_SECCOMP)
  target_compile_definitions(graphc_runtime PRIVATE GRAPHC_SECCOMP)
  message(STATUS "GraphC execution worker: process limits and mandatory post-link seccomp filter")
else()
  message(STATUS "GraphC execution worker: process limits, no syscall filter")
endif()
if(GRAPHC_SANITIZE)
  target_compile_definitions(graph-runner PRIVATE GRAPHC_SANITIZED)
  target_compile_definitions(graphc_runtime PRIVATE GRAPHC_SANITIZED)
  set_source_files_properties(lib/Packages/NativeImports.cpp PROPERTIES
    COMPILE_DEFINITIONS GRAPHC_SANITIZED)
endif()
add_dependencies(graphc_runtime graph-runner)
include(cmake/DeviceWorkers.cmake)

# The standalone certificate checker links neither the solver nor code generation.
add_library(graphc_certificates lib/Proof/Checker.cpp lib/Proof/Theorem.cpp lib/Proof/Circuit.cpp)
target_link_libraries(graphc_certificates PUBLIC graphc_semantics)
add_executable(graph-proof tools/graph-proof/main.cpp)
target_link_libraries(graph-proof PRIVATE graphc_certificates graphc_wire)

add_library(graphc_verification lib/Verification/Observation.cpp
  lib/Library/Bounds.cpp lib/Library/Generics.cpp lib/Verification/Parametric.cpp
  lib/Library/Templates.cpp lib/Verification/Specializations.cpp lib/Verification/Differentiation.cpp lib/Verification/Reverse.cpp
  lib/Library/Records.cpp lib/Library/Queries.cpp lib/Library/Resolution.cpp
  lib/Library/Matching.cpp lib/Library/Compatibility.cpp lib/Library/Plan.cpp lib/Library/Dataflow.cpp
  lib/Library/Recovery.cpp
  lib/Packages/Manifest.cpp lib/Packages/Resolve.cpp lib/Packages/Package.cpp
  lib/Packages/AdapterTrust.cpp lib/Packages/Wrappers.cpp lib/Packages/NativeImports.cpp
  lib/Packages/Upgrade.cpp lib/Packages/Native.cpp lib/Packages/Lifetimes.cpp lib/Packages/Classifications.cpp lib/Packages/Obligations.cpp lib/Packages/ObligationSummary.cpp
  lib/Verification/Policy.cpp lib/Verification/Engineering.cpp lib/Verification/Requirements.cpp lib/Verification/AnalysisPolicy.cpp
  lib/Verification/Assertions.cpp lib/Verification/Component.cpp
  lib/Verification/Tests.cpp lib/Verification/Sampling.cpp
  lib/Verification/Invariants.cpp
  lib/Verification/Translation.cpp lib/Verification/LLVMExecution.cpp lib/Verification/CallEffects.cpp
  lib/Verification/RuntimeReference.cpp lib/Verification/LoopValidation.cpp
  lib/Verification/TaskValidation.cpp
  lib/Verification/ProgramValidation.cpp
  lib/Verification/Machine.cpp lib/Verification/MachineLoop.cpp lib/Verification/ObjectReader.cpp
  lib/Verification/AArch64.cpp lib/Verification/X86.cpp
  lib/Verification/WasmProgram.cpp lib/Verification/WasmExecution.cpp
  lib/Verification/Device.cpp lib/Verification/GPUExecution.cpp lib/Verification/Shader.cpp
  lib/Verification/Finite.cpp lib/Verification/Reachability.cpp
  lib/Verification/Transitions.cpp lib/Verification/Temporal.cpp
  lib/Verification/Evaluations.cpp
  lib/Verification/CrashConsistency.cpp
  lib/Verification/Distributed.cpp lib/Verification/Transactions.cpp
  lib/Verification/Certificates.cpp
  lib/Verification/Behavior.cpp
  lib/Verification/Adequacy.cpp lib/Verification/Contracts.cpp lib/Verification/Solver.cpp lib/Verification/Symbolic.cpp
  lib/Verification/SymbolicMemory.cpp lib/Verification/SymbolicArena.cpp
  lib/Verification/SymbolicTables.cpp lib/Verification/SymbolicOrder.cpp
  lib/Verification/Variants.cpp
  lib/Verification/Equivalence.cpp lib/Verification/Relation.cpp lib/Verification/Optimization.cpp lib/Verification/Tuning.cpp
  lib/Verification/StorageRelation.cpp
  lib/Verification/SMT.cpp
  lib/Verification/SMTPrinter.cpp)
target_link_libraries(graphc_verification PUBLIC graphc_runtime PRIVATE graphc_certificates GraphC::Z3 GraphC::LLVM GraphC::MLIR)

add_executable(graph-opt tools/graph-opt/main.cpp)
target_link_libraries(graph-opt PRIVATE graphc_compiler)

add_library(graphc_api lib/API/Methods.cpp lib/API/Describe.cpp lib/Packages/Sources.cpp
  lib/API/Session.cpp lib/API/Workflow.cpp lib/API/Context.cpp lib/API/VerificationStage.cpp lib/API/Experiment.cpp lib/API/Release.cpp lib/API/Differentiation.cpp lib/API/Optimization.cpp lib/API/Async.cpp lib/API/Tensor.cpp lib/API/Live.cpp lib/API/LiveStore.cpp lib/API/Upload.cpp lib/API/Execute.cpp lib/API/Inspect.cpp lib/API/Edit.cpp
  lib/API/Packages.cpp lib/API/Workspace.cpp lib/API/WorkspaceGraph.cpp lib/API/WorkspaceFiles.cpp
  lib/Packages/Conformance.cpp
  lib/API/SourceBuild.cpp lib/API/Application.cpp lib/API/ApplicationSource.cpp lib/API/ApplicationBuild.cpp
  lib/API/Library.cpp lib/API/Coverage.cpp lib/API/Discovery.cpp lib/API/LibraryComparison.cpp
  lib/API/Composition.cpp lib/API/Dataflow.cpp lib/API/Hierarchy.cpp lib/API/Partition.cpp lib/API/Construction.cpp lib/API/Repair.cpp
  lib/API/MutationTest.cpp
  lib/API/Hypotheses.cpp lib/API/Inference.cpp lib/API/Planning.cpp
  lib/API/Generics.cpp lib/API/Improvement.cpp
  lib/API/References.cpp lib/API/Expressions.cpp lib/API/Extract.cpp lib/API/Merge.cpp
  lib/API/Structural.cpp lib/API/Find.cpp lib/API/Refactor.cpp
  lib/API/Signature.cpp lib/API/Transform.cpp lib/API/Equivalence.cpp)
target_link_libraries(graphc_api PUBLIC graphc_verification graphc_wire PRIVATE GraphC::LLVM)

add_executable(graph-mcp tools/graph-mcp/main.cpp tools/Project.cpp)
target_link_libraries(graph-mcp PRIVATE graphc_api Threads::Threads)
target_compile_definitions(graph-mcp PRIVATE GRAPHC_VERSION="${PROJECT_VERSION}")

set(graphc_standard "${PROJECT_BINARY_DIR}/generated/Standard.inc")
add_custom_command(OUTPUT "${graphc_standard}"
  COMMAND "${Python3_EXECUTABLE}" -B -m stdlib.generate "${graphc_standard}"
  DEPENDS stdlib/__init__.py stdlib/generate.py stdlib/graph.py stdlib/numeric.py stdlib/collections.py
          stdlib/encoding.py stdlib/strings.py stdlib/services.py stdlib/json.py stdlib/net.py
          stdlib/resources.py stdlib/checked.py
          stdlib/http.py stdlib/http_head.py stdlib/http_syntax.py stdlib/http_body.py stdlib/http_response.py
          stdlib/coverage.py stdlib/json_lines.py stdlib/specializations.py stdlib/composition.py stdlib/generics.py
  WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
  VERBATIM)
target_sources(graphc_api PRIVATE lib/API/Standard.cpp "${graphc_standard}")
target_include_directories(graphc_api PRIVATE "${PROJECT_BINARY_DIR}/generated")
add_executable(graphc tools/graphc/main.cpp tools/graphc/Session.cpp tools/graphc/LiveServer.cpp tools/graphc/Cache.cpp tools/graphc/Release.cpp
  tools/graphc/Deployment.cpp tools/graphc/Coordinator.cpp tools/graphc/Replica.cpp
  tools/graphc/Standard.cpp tools/graphc/Application.cpp tools/Project.cpp
  tools/graphc/Build.cpp tools/graphc/Snapshot.cpp tools/graphc/SMT.cpp tools/graphc/Certificate.cpp tools/graphc/Packages.cpp)
target_include_directories(graphc PRIVATE "${PROJECT_BINARY_DIR}/generated")
target_link_libraries(graphc PRIVATE graphc_api graphc_bindings graphc_exchange GraphC::LLVM SQLite::SQLite3
  GraphC::Z3 GraphC::Sodium)
target_compile_definitions(graphc PRIVATE GRAPHC_VERSION="${PROJECT_VERSION}")

include(cmake/QueryVersions.cmake)
get_target_property(graphc_native_compiler_stamps graphc_compiler COMPILE_DEFINITIONS)
list(FILTER graphc_native_compiler_stamps INCLUDE REGEX "^GRAPHC_(MLIR|IR|OBJECT)_VERSION=")
set_property(SOURCE lib/API/ApplicationBuild.cpp APPEND PROPERTY COMPILE_DEFINITIONS
  GRAPHC_VERSION="${PROJECT_VERSION}" ${graphc_native_compiler_stamps})
include(cmake/Install.cmake)

if(BUILD_TESTING)
  add_subdirectory(tests)
endif()

option(GRAPHC_BUILD_BENCHMARKS "Build the graph and compiler benchmark driver" ${BUILD_TESTING})
if(GRAPHC_BUILD_BENCHMARKS)
  add_executable(graph-bench benchmarks/main.cpp benchmarks/Program.cpp)
  target_link_libraries(graph-bench PRIVATE graphc_api)
  if(BUILD_TESTING)
    add_test(NAME bench.smoke COMMAND ${Python3_EXECUTABLE}
      ${PROJECT_SOURCE_DIR}/tests/Integration/benchmark.py $<TARGET_FILE_DIR:graph-bench>)
    set_tests_properties(bench.smoke PROPERTIES TIMEOUT 180)
    add_test(NAME bench.authoring COMMAND graph-bench 1000 fanout 1 authoring)
    add_test(NAME bench.restart COMMAND ${Python3_EXECUTABLE}
      ${PROJECT_SOURCE_DIR}/benchmarks/restart.py --bin $<TARGET_FILE_DIR:graph-bench>
      --nodes 1100 --edits 2)
    add_test(NAME bench.discovery COMMAND ${Python3_EXECUTABLE}
      ${PROJECT_SOURCE_DIR}/benchmarks/discovery.py --bin $<TARGET_FILE_DIR:graph-bench>
      --nodes 2100)
    add_test(NAME bench.fixtures COMMAND ${Python3_EXECUTABLE}
      ${PROJECT_SOURCE_DIR}/benchmarks/fixtures.py --bin $<TARGET_FILE_DIR:graph-bench>
      --count 2 --bytes 262145 --trials 1)
    add_test(NAME bench.history COMMAND ${Python3_EXECUTABLE}
      ${PROJECT_SOURCE_DIR}/benchmarks/history.py --bin $<TARGET_FILE_DIR:graph-bench>
      --versions 3 6 --trials 2)
    add_test(NAME bench.guards COMMAND ${Python3_EXECUTABLE}
      ${PROJECT_SOURCE_DIR}/benchmarks/guards.py --bin $<TARGET_FILE_DIR:graph-bench>
      --nodes 1024 --trials 1)
    set_tests_properties(bench.restart bench.discovery bench.fixtures bench.history bench.guards
      PROPERTIES TIMEOUT 180)
  endif()
endif()
