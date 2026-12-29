# Reconfigure if the implementation of a built-in query changes. These build
# stamps are version strings. All graph, query and blob IDs still use BLAKE3.
function(graphc_query_version target stage revision)
  set(recipe "graphc/${stage}/${revision}\n")
  foreach(source IN LISTS ARGN)
    set(file "${PROJECT_SOURCE_DIR}/${source}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${file}")
    file(SHA256 "${file}" digest)
    string(APPEND recipe "${digest}\n")
  endforeach()
  string(SHA256 version "${recipe}")
  target_compile_definitions(${target} PRIVATE "GRAPHC_${stage}_VERSION=\"${revision}-${version}\"")
endfunction()

set(graph include/graphc/Graph/Graph.h lib/Graph/Graph.cpp
  include/graphc/Graph/Value.h lib/Graph/Value.cpp
  include/graphc/Graph/Identity.h lib/Graph/Identity.cpp lib/Graph/Hasher.h)
set(types include/graphc/Semantics/Tasks.h lib/Semantics/Tasks.cpp
  include/graphc/Semantics/Function.h lib/Semantics/Function.cpp
  include/graphc/Graph/Expressions.h lib/Graph/Operands.h
  include/graphc/Semantics/Type.h lib/Semantics/Type.cpp lib/Semantics/Body.h lib/Semantics/TypeReferences.h
  lib/Semantics/Layouts.h include/graphc/Semantics/Storage.h lib/Semantics/Collections.cpp
  lib/Semantics/Ownership.h lib/Semantics/Ownership.cpp)
set(sites lib/Semantics/Sites.h)
set(guards include/graphc/Lowering/GuardCodes.h)
set(abi ${guards} include/graphc/Lowering/Compiler.h lib/Lowering/ABI.cpp)
set(dialect include/graphc/Dialect/Semantic/Sem.h include/graphc/Dialect/Semantic/Sem.td
  lib/Dialect/Semantic/Sem.cpp lib/Lowering/MLIR.h)
set(evidence ${guards} include/graphc/Verification/Verification.h include/graphc/Verification/Policy.h
  lib/Verification/Observation.cpp
  include/graphc/Runtime/Input.h lib/Runtime/Input.cpp
  include/graphc/Runtime/Output.h lib/Runtime/Output.cpp)
graphc_query_version(graphc_semantics TYPE 15 ${graph} ${types} ${sites}
  lib/Semantics/Failures.h lib/Semantics/Failures.cpp lib/Semantics/Check.cpp lib/Semantics/Invariant.h
  lib/Semantics/Functions.cpp lib/Semantics/Functions.h lib/Semantics/Detached.h)
graphc_query_version(graphc_semantics MODULE 8 ${graph} ${types} lib/Semantics/Check.cpp lib/Semantics/Invariant.h
  include/graphc/Semantics/Module.h lib/Semantics/Module.cpp)
graphc_query_version(graphc_compiler TENSOR 1 ${types} lib/Semantics/Check.cpp
  include/graphc/Lowering/Tensor.h lib/Lowering/Tensor.cpp)
graphc_query_version(graphc_api TENSOR_EXECUTION 2
  include/graphc/Lowering/Tensor.h lib/Lowering/Tensor.cpp
  include/graphc/Runtime/Tensor.h lib/Runtime/Tensor.cpp lib/Runtime/Runner.cpp
  lib/API/Tensor.cpp)
set(gpu ${types} ${dialect} include/graphc/Lowering/Accelerator.h lib/Lowering/Accelerator.cpp)
graphc_query_version(graphc_compiler GPU 2 ${gpu})
graphc_query_version(graphc_compiler SHADER 2 ${gpu})
graphc_query_version(graphc_compiler VENDOR_SHADER 1 ${gpu})
graphc_query_version(graphc_compiler MLIR 15 ${sites} ${types} ${abi} ${dialect}
  lib/Semantics/LocalBytes.h
  lib/Lowering/Materialize.h lib/Lowering/Materialize.cpp lib/Lowering/Codegen.cpp
  lib/Semantics/Functions.h lib/Semantics/Functions.cpp)
graphc_query_version(graphc_compiler IR 6 ${abi} ${types} ${dialect} lib/Lowering/Lower.cpp)
graphc_query_version(graphc_compiler WASM 1 ${abi} ${types} ${dialect}
  lib/Lowering/Lower.cpp lib/Lowering/WebAssembly.cpp lib/Lowering/WebAssembly.h)
graphc_query_version(graphc_compiler OBJECT 8 ${abi} lib/Lowering/Codegen.cpp
  lib/Lowering/FrameSIMD.h lib/Lowering/FrameSIMD.cpp)
set(symbolic ${sites} ${graph} ${types} ${evidence}
  lib/Semantics/Check.cpp lib/Semantics/Invariant.h lib/Verification/Slots.h
  lib/Verification/SymbolicOutput.h lib/Verification/Symbolic.h lib/Verification/Symbolic.cpp
  lib/Verification/SymbolicMemory.cpp lib/Verification/SymbolicArena.cpp
  lib/Verification/SymbolicTables.cpp lib/Verification/SymbolicOrder.cpp lib/Verification/Variants.cpp
  lib/Verification/Solver.h lib/Verification/Solver.cpp lib/Verification/Contracts.cpp
  include/graphc/Verification/Library.h lib/Library/Generics.h lib/Library/Generics.cpp
  lib/Verification/Parametric.cpp)
graphc_query_version(graphc_verification CONTRACT 17 ${symbolic})
graphc_query_version(graphc_verification BEHAVIOR 2 ${symbolic}
  lib/Verification/ExternalTrace.h lib/Verification/ClosedProgram.h lib/Verification/Behavior.cpp)
graphc_query_version(graphc_verification ADEQUACY 1 ${symbolic} lib/Verification/Adequacy.cpp)
set(certificate_kernel ${graph} ${types} ${sites} lib/Semantics/Check.cpp lib/Semantics/Detached.h
  lib/Semantics/Failures.h lib/Semantics/Failures.cpp
  include/graphc/Verification/Certificate.h lib/Proof/Decision.h lib/Proof/Circuit.cpp
  lib/Proof/Checker.cpp lib/Proof/Theorem.cpp)
graphc_query_version(graphc_verification CERTIFICATE 3 ${certificate_kernel} lib/Verification/Certificates.cpp)
set(finite ${graph} ${sites} ${types} lib/Semantics/Check.cpp lib/Verification/ClosedProgram.h
  lib/Verification/Sampling.cpp lib/Verification/Sampling.h lib/Verification/Finite.cpp
  lib/Verification/Finite.h lib/Verification/Reachability.cpp lib/Verification/Reachability.h)
set(finite_steps ${finite} ${guards} lib/Verification/Evaluations.h lib/Verification/Evaluations.cpp)
graphc_query_version(graphc_verification TRANSACTIONS 1 ${finite_steps}
  lib/Verification/Transitions.cpp lib/Verification/Transactions.cpp)
graphc_query_version(graphc_verification DISTRIBUTED 1 ${finite_steps} lib/Verification/Distributed.cpp)
graphc_query_version(graphc_verification FINITE_STEP 1 ${finite_steps})
graphc_query_version(graphc_verification CRASH 1 ${finite_steps} lib/Verification/CrashConsistency.cpp)
graphc_query_version(graphc_verification STATES 1 ${finite} lib/Verification/Transitions.cpp)
graphc_query_version(graphc_verification TEMPORAL 1 ${symbolic} ${finite} lib/Verification/Temporal.cpp)
set(machine lib/Verification/Machine.h lib/Verification/Machine.cpp lib/Verification/MachineLoop.h
  lib/Verification/MachineLoop.cpp lib/Verification/ObjectReader.cpp
  lib/Verification/AArch64.cpp lib/Verification/X86.cpp)
graphc_query_version(graphc_verification TRANSLATION 14 ${machine} ${symbolic} ${abi}
  lib/Semantics/LocalBytes.h
  lib/Verification/RuntimeReference.cpp lib/Verification/RuntimeReference.h
  lib/Verification/LoopValidation.cpp lib/Verification/LoopValidation.h
  lib/Verification/TaskValidation.cpp lib/Verification/TaskValidation.h
  lib/Verification/ProgramValidation.cpp
  lib/Verification/ByteEffects.h lib/Verification/CallEffects.h lib/Verification/CallEffects.cpp
  lib/Verification/ExternalTrace.h
  lib/Verification/ClosedProgram.h lib/Verification/ScalarFP.h lib/Verification/LLVMExecution.h
  lib/Verification/LLVMExecution.cpp lib/Verification/WasmProgram.h lib/Verification/WasmProgram.cpp
  lib/Verification/WasmExecution.cpp lib/Verification/Translation.cpp
  lib/Verification/Device.h lib/Verification/Device.cpp lib/Verification/GPUExecution.cpp
  lib/Verification/Shader.cpp include/graphc/Runtime/Protocol.h include/graphc/Verification/Translation.h)
graphc_query_version(graphc_verification INVARIANTS 2 ${symbolic} lib/Verification/Invariants.cpp)
graphc_query_version(graphc_verification GENERIC 1 ${symbolic})
graphc_query_version(graphc_verification REVERSE_AD 1 ${types} ${graph}
  lib/Verification/ClosedProgram.h lib/Verification/Differentiation.h
  lib/Verification/Differentiation.cpp lib/Verification/Reverse.cpp)
graphc_query_version(graphc_verification AD 3 ${types} ${graph}
  lib/Verification/Differentiation.h lib/Verification/Differentiation.cpp
  include/graphc/Verification/Library.h lib/Library/Records.cpp)
graphc_query_version(graphc_verification ALGEBRA 3 ${symbolic}
  lib/Verification/ClosedProgram.h lib/Verification/Specializations.cpp)
graphc_query_version(graphc_verification SPECIALIZATION 2 ${types}
  lib/Semantics/Flow.cpp lib/Library/Templates.cpp lib/Library/Templates.h
  lib/Library/Records.cpp lib/Verification/Specializations.cpp include/graphc/Verification/Library.h)
graphc_query_version(graphc_verification LIBRARY_PROFILE 3 ${types} include/graphc/Packages/Native.h
  include/graphc/Verification/Library.h lib/Library/Queries.cpp)
graphc_query_version(graphc_verification LIBRARY_BINDING 2 ${types} include/graphc/Packages/Native.h
  include/graphc/Verification/Library.h lib/Library/Queries.cpp)
graphc_query_version(graphc_verification LIBRARY_RESOURCE 1 ${types}
  include/graphc/Verification/Library.h lib/Library/Queries.cpp)
graphc_query_version(graphc_verification BOUNDS 2 ${graph} ${types}
  lib/Semantics/Check.cpp lib/Library/Bounds.h lib/Library/Bounds.cpp
  lib/Runtime/Memory.h lib/Runtime/Memory.c tools/graph-runner/Transfers.h
  lib/Lowering/Materialize.cpp)
graphc_query_version(graphc_verification LIBRARY_RESOLUTION 7 ${graph} ${types}
  include/graphc/Verification/Library.h lib/Library/Queries.cpp lib/Library/Resolution.cpp
  lib/Library/Dataflow.h lib/Library/Dataflow.cpp lib/Library/Recovery.cpp)
graphc_query_version(graphc_verification IMPLICATION 1 ${symbolic}
  include/graphc/Verification/Library.h lib/Library/Queries.cpp)
graphc_query_version(graphc_verification PGO 2 ${symbolic} lib/Verification/ClosedProgram.h
  lib/Verification/Optimization.h lib/Verification/Optimization.cpp lib/Verification/Tuning.cpp
  lib/Verification/Relation.h lib/Verification/Relation.cpp lib/Library/Records.cpp
  include/graphc/Runtime/Protocol.h)
graphc_query_version(graphc_verification EQUIVALENCE 5 ${symbolic}
  include/graphc/Verification/Equivalence.h lib/Verification/Equivalence.cpp
  lib/Verification/Relation.h lib/Verification/Relation.cpp lib/Verification/StorageRelation.cpp)
graphc_query_version(graphc_verification SMT 14 ${symbolic}
  lib/Verification/SMTPrinter.h lib/Verification/SMTPrinter.cpp)
set(worker ${graph} ${types} ${abi} include/graphc/Runtime/Protocol.h tools/graph-runner/main.cpp
  tools/graph-runner/Metal.mm lib/Runtime/Accelerator.cpp
  tools/graph-runner/Filter.h tools/graph-runner/Filter.cpp tools/graph-runner/Transfers.h
  tools/graph-runner/Tasks.h lib/Runtime/HostProcess.h lib/Runtime/TaskRuntime.h lib/Runtime/Tasks.c
  lib/Runtime/Memory.h lib/Runtime/Memory.c)
foreach(target graph-runner graphc_runtime)
  graphc_query_version(${target} WORKER "${GRAPHC_LLVM_VERSION}-${GRAPHC_SANITIZE}-${GRAPHC_SECCOMP}" ${worker})
endforeach()
set(graphc_device_implementation_sources ${graph} ${types}
  include/graphc/Runtime/DeviceProtocol.h include/graphc/Runtime/Protocol.h
  tools/graph-device/main.cpp tools/graph-device/Device.h
  tools/graph-device/Adreno.cpp tools/graph-device/GPU.cpp tools/graph-device/QNN.cpp
  cmake/DeviceWorkers.cmake cmake/QnnConfig.h.in)
foreach(target graphc_runtime ${graphc_device_targets})
  graphc_query_version(${target} DEVICE "1-${GRAPHC_SANITIZE}" ${graphc_device_implementation_sources})
endforeach()
set(fixtures include/graphc/Runtime/Fixture.h lib/Runtime/Fixture.cpp
  include/graphc/Runtime/Input.h lib/Runtime/Input.cpp)
graphc_query_version(graphc_runtime WASM_LINK 1 ${abi} include/graphc/Runtime/WebAssembly.h
  lib/Runtime/Executable.cpp lib/Runtime/HostProcess.h)
graphc_query_version(graphc NATIVE_ARCHIVE 1 tools/graphc/Build.cpp
  include/graphc/Runtime/Library.h lib/Runtime/Library.cpp)
graphc_query_version(graphc_runtime FIXTURE 1 ${graph} ${fixtures} include/graphc/Semantics/Function.h)
graphc_query_version(graphc_verification TEST 15 ${sites} ${graph} ${types} ${abi} ${evidence} ${fixtures}
  include/graphc/Runtime/Protocol.h include/graphc/Runtime/Runner.h
  lib/Semantics/Check.cpp lib/Semantics/Invariant.h lib/Verification/Tests.cpp lib/Runtime/Runner.cpp
  include/graphc/Runtime/Capabilities.h lib/Runtime/Capabilities.cpp lib/Runtime/Buffers.h
  lib/Runtime/Stream.h lib/Runtime/Stream.cpp lib/Runtime/Broker.h lib/Runtime/Broker.cpp
  lib/Runtime/Process.h lib/Runtime/Process.cpp lib/Runtime/HostProcess.h
  include/graphc/API/JSON.h lib/API/Parse.cpp lib/API/JSON.cpp
  lib/Runtime/HostObject.h lib/Runtime/Reply.h lib/Runtime/Reply.cpp
  lib/Verification/Sampling.h lib/Verification/Sampling.cpp)
graphc_query_version(graphc_verification ADAPTER_PROBE 3 ${types} ${abi}
  include/graphc/Runtime/NativeBinding.h include/graphc/Packages/Native.h
  lib/Packages/AdapterTrust.cpp lib/Packages/Conformance.cpp lib/Packages/Native.cpp
  lib/Packages/Wrappers.cpp lib/Packages/Wrappers.h
  lib/Runtime/Process.h lib/Runtime/Process.cpp lib/Runtime/HostProcess.h
  lib/Packages/Lifetimes.cpp lib/Runtime/Native.c lib/Runtime/NativeOptions.c
  lib/Runtime/NativeRecord.c lib/Runtime/Hosts.cpp lib/Runtime/Memory.c
  lib/Runtime/Guard.c lib/Runtime/Frame.c lib/Runtime/FrameCommand.c lib/Runtime/MemoryCommand.c)
graphc_query_version(graphc_verification OBLIGATION_SUMMARY 4 ${graph} ${types} ${sites}
  include/graphc/Packages/Native.h include/graphc/Runtime/Protocol.h
  lib/Packages/Classifications.cpp include/graphc/Semantics/Module.h lib/Semantics/Module.cpp
  lib/Packages/Obligations.cpp lib/Packages/ObligationSummary.h lib/Packages/ObligationSummary.cpp)
