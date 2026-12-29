include(GoogleTest)
add_executable(graphc_tests Unit/ArchiveTest.cpp Unit/CacheTest.cpp Unit/ToolchainTest.cpp Unit/GraphTest.cpp Unit/ExpressionsTest.cpp Unit/StoreTest.cpp Unit/JournalTest.cpp Unit/PagesTest.cpp Unit/SearchTest.cpp Unit/CompilerTest.cpp Unit/LibraryTest.cpp Unit/ComponentTest.cpp Unit/ModuleTest.cpp Unit/SessionTest.cpp Unit/ReplyTest.cpp
  Invalidation/Catalog.cpp Invalidation/Constants.cpp Invalidation/Functions.cpp Invalidation/Layouts.cpp Invalidation/QueryTest.cpp Invalidation/Parallel.cpp Integration/RunnerTest.cpp Verification/TestCases.cpp
  Verification/Input.cpp Verification/Fixtures.cpp Verification/Output.cpp Verification/Structures.cpp Verification/Fold.cpp Verification/Induction.cpp Verification/ProofIndex.cpp Verification/Contracts.cpp Verification/ObligationSummary.cpp Verification/SMT.cpp Verification/Release.cpp Verification/Policy.cpp Verification/Sampling.cpp)
target_sources(graphc_tests PRIVATE Unit/ValuesTest.cpp Verification/ExtendedValues.cpp)
target_sources(graphc_tests PRIVATE Unit/CapabilitiesTest.cpp Verification/Capabilities.cpp)
target_sources(graphc_tests PRIVATE Unit/ServiceTest.cpp Unit/NativeTest.cpp Unit/TasksTest.cpp Unit/AsyncTest.cpp ../lib/Runtime/Tasks.c)
target_sources(graphc_tests PRIVATE Unit/RefactorTest.cpp Unit/BindingsTest.cpp)
target_sources(graphc_tests PRIVATE Unit/PackageTest.cpp)
target_sources(graphc_tests PRIVATE Invalidation/SemanticLibrary.cpp Invalidation/Bounds.cpp)
target_sources(graphc_tests PRIVATE Unit/MemoryTest.cpp Verification/Memory.cpp)
target_link_libraries(graphc_tests PRIVATE graphc_memory)
target_sources(graphc_tests PRIVATE Verification/Composition.cpp Verification/Equivalence.cpp
  Verification/Translation.cpp Verification/DeviceTranslation.cpp
  Verification/Temporal.cpp Verification/Certificates.cpp)
target_link_libraries(graphc_tests PRIVATE graphc_api graphc_bindings graphc_exchange GraphC::MLIR GraphC::Z3 SQLite::SQLite3 GTest::gtest_main)
set(graphc_unit_timeout 90)
if(GRAPHC_SANITIZE)
  # The paged catalog and deep contract tests run full uncached comparisons.
  # Allow instrumented builds on emulated hosts to finish these workloads.
  set(graphc_unit_timeout 240)
endif()
gtest_discover_tests(graphc_tests DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT ${graphc_unit_timeout})
add_test(NAME cli.version COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/version.py $<TARGET_FILE:graphc>)
find_program(GRAPHC_FILECHECK NAMES FileCheck HINTS "${LLVM_TOOLS_BINARY_DIR}" REQUIRED)
find_program(GRAPHC_LIT NAMES llvm-lit lit HINTS "${LLVM_TOOLS_BINARY_DIR}")
if(GRAPHC_LIT)
  add_test(NAME dialect.lit COMMAND ${GRAPHC_LIT} -sv -j 2
    "-Dgraph_opt=$<TARGET_FILE:graph-opt>" "-Dfilecheck=${GRAPHC_FILECHECK}"
    "-Dexec_root=${CMAKE_CURRENT_BINARY_DIR}/Dialect"
    "${CMAKE_CURRENT_SOURCE_DIR}/Dialect")
  set_tests_properties(dialect.lit PROPERTIES TIMEOUT 90)
else()
  add_test(NAME dialect.filecheck COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/Dialect/check.py $<TARGET_FILE:graph-opt> ${GRAPHC_FILECHECK})
  set_tests_properties(dialect.filecheck PROPERTIES TIMEOUT 90)
endif()
target_compile_definitions(graphc_tests PRIVATE GRAPHC_RUNNER="$<TARGET_FILE:graph-runner>")
if(GRAPHC_SECCOMP)
  add_executable(graphc_filter_probe Integration/FilterTest.cpp
    ${PROJECT_SOURCE_DIR}/lib/Runtime/Tasks.c
    ${PROJECT_SOURCE_DIR}/tools/graph-runner/Filter.cpp)
  target_link_libraries(graphc_filter_probe PRIVATE graphc_options)
  target_compile_definitions(graphc_filter_probe PRIVATE GRAPHC_SECCOMP)
  if(GRAPHC_SANITIZE)
    target_compile_definitions(graphc_filter_probe PRIVATE GRAPHC_SANITIZED)
  endif()
  add_test(NAME runner.seccomp COMMAND graphc_filter_probe)
  add_test(NAME runner.seccomp_external COMMAND graphc_filter_probe external)
  add_test(NAME runner.seccomp_tasks COMMAND graphc_filter_probe tasks)
  set_tests_properties(runner.seccomp runner.seccomp_external runner.seccomp_tasks PROPERTIES TIMEOUT 5)
endif()
add_executable(graphc_broker_cancel_test Integration/BrokerCancellation.cpp)
target_link_libraries(graphc_broker_cancel_test PRIVATE graphc_runtime graphc_wire)
add_test(NAME runner.broker_cancellation COMMAND graphc_broker_cancel_test)
set_tests_properties(runner.broker_cancellation PROPERTIES TIMEOUT 20)
add_test(NAME runner.protocol COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/worker.py $<TARGET_FILE:graph-runner>)
add_test(NAME cli.demo COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/demo.py $<TARGET_FILE:graphc>)
add_test(NAME cli.arguments COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/arguments.py $<TARGET_FILE:graphc>
  $<TARGET_FILE:graph-mcp> $<TARGET_FILE:graph-opt>)
set_tests_properties(cli.arguments PROPERTIES TIMEOUT 90)
add_test(NAME cli.targets COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/targets.py $<TARGET_FILE:graphc> $<TARGET_FILE:graph-mcp>)
add_test(NAME cli.library COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/library.py $<TARGET_FILE:graphc>
  ${PROJECT_SOURCE_DIR}/examples ${CMAKE_C_COMPILER} ${CMAKE_CXX_COMPILER})
set_tests_properties(cli.targets cli.library PROPERTIES TIMEOUT 180)
add_test(NAME cli.bindings COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/bindings.py $<TARGET_FILE:graphc>)
set_tests_properties(cli.bindings PROPERTIES TIMEOUT 300)
add_test(NAME acceptance.completion COMMAND ${Python3_EXECUTABLE}
  ${PROJECT_SOURCE_DIR}/examples/completion.py --bin $<TARGET_FILE_DIR:graph-mcp>)
set_tests_properties(acceptance.completion PROPERTIES TIMEOUT 180)
set(training_options)
if(GRAPHC_WASM_LD)
  list(APPEND training_options --browser)
endif()
add_test(NAME acceptance.training COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/training.py --bin $<TARGET_FILE_DIR:graph-mcp>
  ${training_options})
set_tests_properties(acceptance.training PROPERTIES TIMEOUT 180)
add_test(NAME acceptance.demos COMMAND ${Python3_EXECUTABLE}
  ${PROJECT_SOURCE_DIR}/examples/demos.py --bin $<TARGET_FILE_DIR:graph-mcp>)
add_test(NAME api.selected COMMAND ${Python3_EXECUTABLE}
  ${PROJECT_SOURCE_DIR}/examples/agent.py --bin $<TARGET_FILE_DIR:graph-mcp>
  --selected-tools --structured-only)
set_tests_properties(acceptance.demos api.selected PROPERTIES TIMEOUT 120)
add_test(NAME api.protocol COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/protocol.py $<TARGET_FILE:graphc>
  $<TARGET_FILE:graph-mcp> ${PROJECT_SOURCE_DIR}/examples/increment.json)
set_tests_properties(api.protocol PROPERTIES TIMEOUT 120)
add_test(NAME api.project COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/project.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.project PROPERTIES TIMEOUT 420)
add_test(NAME acceptance.service COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/service.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(acceptance.service PROPERTIES TIMEOUT 420)
set(sanitizer_flags)
if(GRAPHC_SANITIZE)
  list(APPEND sanitizer_flags --sanitize)
endif()
add_test(NAME acceptance.runtime_errors COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/runtime_errors.py --bin $<TARGET_FILE_DIR:graphc>
  --cc ${CMAKE_C_COMPILER} --cxx ${CMAKE_CXX_COMPILER} ${sanitizer_flags})
set_tests_properties(acceptance.runtime_errors PROPERTIES TIMEOUT 180)
add_test(NAME acceptance.native_imports COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/native_imports.py --bin $<TARGET_FILE_DIR:graphc>
  --cc ${CMAKE_C_COMPILER} ${sanitizer_flags})
add_test(NAME acceptance.wrappers COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/wrappers.py --bin $<TARGET_FILE_DIR:graphc>
  --cc ${CMAKE_C_COMPILER})
set_tests_properties(acceptance.native_imports acceptance.wrappers PROPERTIES TIMEOUT 180)
add_test(NAME acceptance.native_bindings COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/native_bindings.py --bin $<TARGET_FILE_DIR:graphc>
  --cc ${CMAKE_C_COMPILER})
set_tests_properties(acceptance.native_bindings PROPERTIES TIMEOUT 240)
add_test(NAME acceptance.checked_composition COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/checked_composition.py --bin $<TARGET_FILE_DIR:graphc>
  --cc ${CMAKE_C_COMPILER})
set_tests_properties(acceptance.checked_composition PROPERTIES TIMEOUT 180)
add_test(NAME acceptance.resource_lifetimes COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/resource_lifetimes.py --bin $<TARGET_FILE_DIR:graphc>
  --cc ${CMAKE_C_COMPILER})
set_tests_properties(acceptance.resource_lifetimes PROPERTIES TIMEOUT 180)
add_test(NAME acceptance.obligations COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/obligations.py --bin $<TARGET_FILE_DIR:graphc>
  --cc ${CMAKE_C_COMPILER})
set_tests_properties(acceptance.obligations PROPERTIES TIMEOUT 180)
add_test(NAME acceptance.transport COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/transport.py --bin $<TARGET_FILE_DIR:graphc>
  --cc ${CMAKE_C_COMPILER})
set_tests_properties(acceptance.transport PROPERTIES TIMEOUT 180)
add_test(NAME acceptance.http COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/http_protocol.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(acceptance.http PROPERTIES TIMEOUT 420)
add_test(NAME api.preview COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/preview.py $<TARGET_FILE:graphc>
  $<TARGET_FILE:graph-mcp> ${PROJECT_SOURCE_DIR}/examples)
add_test(NAME api.proof_gated_edits COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/proof_gated_edits.py
  $<TARGET_FILE:graph-mcp> ${PROJECT_SOURCE_DIR}/examples)
add_test(NAME api.references COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/refs.py $<TARGET_FILE:graphc>
  $<TARGET_FILE:graph-mcp> ${PROJECT_SOURCE_DIR}/examples)
set_tests_properties(api.preview api.proof_gated_edits api.references PROPERTIES TIMEOUT 120)
add_test(NAME api.interface_diagnostics COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/interface_diagnostics.py $<TARGET_FILE:graphc>
  $<TARGET_FILE:graph-mcp> ${PROJECT_SOURCE_DIR}/examples)
set_tests_properties(api.interface_diagnostics PROPERTIES TIMEOUT 90)
add_test(NAME api.concurrent COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/agents_race.py $<TARGET_FILE:graphc>
  $<TARGET_FILE:graph-mcp> ${PROJECT_SOURCE_DIR}/examples)
set_tests_properties(api.concurrent PROPERTIES TIMEOUT 180)
add_test(NAME api.recovery COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/recovery.py $<TARGET_FILE:graphc>
  $<TARGET_FILE:graph-mcp> ${PROJECT_SOURCE_DIR}/examples)
set_tests_properties(api.recovery PROPERTIES TIMEOUT 120)
add_test(NAME store.upgrade COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/schema.py $<TARGET_FILE:graphc>
  ${PROJECT_SOURCE_DIR}/examples/release.json)
set_tests_properties(store.upgrade PROPERTIES TIMEOUT 180)
add_test(NAME cache.exchange COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/exchange.py $<TARGET_FILE:graphc>
  ${PROJECT_SOURCE_DIR}/examples/increment.json)
set_tests_properties(cache.exchange PROPERTIES TIMEOUT 120)
add_test(NAME cache.node_tests COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/node_cache.py $<TARGET_FILE:graphc>
  ${PROJECT_SOURCE_DIR}/examples/release.json)
set_tests_properties(cache.node_tests PROPERTIES TIMEOUT 120)
add_test(NAME policy.release COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/release.py $<TARGET_FILE:graphc>
  ${PROJECT_SOURCE_DIR}/examples/release.json ${CMAKE_C_COMPILER})
set_tests_properties(policy.release PROPERTIES TIMEOUT 120)
add_test(NAME cli.executable COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/executable.py $<TARGET_FILE:graphc>
  ${PROJECT_SOURCE_DIR}/examples ${CMAKE_C_COMPILER} ${CMAKE_CXX_COMPILER})
set_tests_properties(cli.executable PROPERTIES TIMEOUT 180)
add_test(NAME acceptance.telemetry COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/telemetry.py $<TARGET_FILE:graphc> $<TARGET_FILE:graph-mcp>
  ${PROJECT_SOURCE_DIR}/examples)
add_test(NAME acceptance.base64 COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/base64_test.py --bin $<TARGET_FILE_DIR:graphc>)
add_test(NAME acceptance.agent_workflows COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/agent_workflows.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(acceptance.agent_workflows PROPERTIES TIMEOUT 240)
add_test(NAME api.verification_stages COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/verification_stages.py $<TARGET_FILE:graph-mcp> $<TARGET_FILE:graphc>)
add_test(NAME api.verification_templates COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/verification_templates.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.verification_templates PROPERTIES TIMEOUT 90)
add_test(NAME api.engineering_budgets COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/engineering_budgets.py --bin $<TARGET_FILE_DIR:graphc>)
add_test(NAME acceptance.group_jsonl COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/group_jsonl_test.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(acceptance.group_jsonl PROPERTIES TIMEOUT 240)
add_test(NAME collections.stream COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/stream.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(collections.stream PROPERTIES TIMEOUT 180)
add_test(NAME collections.nested COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/nested.py --bin $<TARGET_FILE_DIR:graphc> --cc ${CMAKE_C_COMPILER})
set_tests_properties(collections.nested PROPERTIES TIMEOUT 180)
add_test(NAME acceptance.packages COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/packages.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(acceptance.packages PROPERTIES TIMEOUT 240)
add_test(NAME acceptance.stdlib_errors COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/stdlib_errors.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(acceptance.stdlib_errors PROPERTIES TIMEOUT 600)
# Give the serial cache-disabled catalog comparison and installed CLI cases
# independent time limits and private stores. The standalone script runs both.
add_test(NAME acceptance.standard_library_catalog COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/standard_library.py --bin $<TARGET_FILE_DIR:graphc>
  --phase catalog)
add_test(NAME acceptance.standard_library COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/standard_library.py --bin $<TARGET_FILE_DIR:graphc>
  --phase runtime)
set_tests_properties(acceptance.standard_library_catalog acceptance.standard_library
  PROPERTIES TIMEOUT 600)
add_test(NAME acceptance.semantic_library COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/semantic_library.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(acceptance.semantic_library PROPERTIES TIMEOUT 420)
add_test(NAME acceptance.verified_composition COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/verified_composition.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(acceptance.verified_composition PROPERTIES TIMEOUT 300)
add_test(NAME acceptance.semantic_generics COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/semantic_generics.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(acceptance.semantic_generics PROPERTIES TIMEOUT 300)
add_test(NAME acceptance.resource_bounds COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/resource_bounds.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(acceptance.resource_bounds PROPERTIES TIMEOUT 420)
add_test(NAME acceptance.group_records COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/group_records_test.py --bin $<TARGET_FILE_DIR:graphc>
  --cc ${CMAKE_C_COMPILER})
set_tests_properties(acceptance.group_records PROPERTIES TIMEOUT 240)
add_test(NAME acceptance.components COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/components_test.py --bin $<TARGET_FILE_DIR:graphc>)
add_test(NAME acceptance.crc32 COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/crc32_test.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(acceptance.telemetry acceptance.base64 acceptance.components acceptance.crc32 PROPERTIES TIMEOUT 240)
add_test(NAME api.exports COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/exports.py $<TARGET_FILE:graphc> $<TARGET_FILE:graph-mcp>
  ${PROJECT_SOURCE_DIR}/examples ${CMAKE_C_COMPILER} ${CMAKE_CXX_COMPILER})
set_tests_properties(api.exports PROPERTIES TIMEOUT 180)
add_test(NAME api.variants COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/variants.py --bin $<TARGET_FILE_DIR:graphc>
  --cc ${CMAKE_C_COMPILER})
set_tests_properties(api.variants PROPERTIES TIMEOUT 180)
if(GRAPHC_WASM_LD)
  set(device_browser_options --browser)
  target_sources(graphc_tests PRIVATE Verification/WasmTranslation.cpp)
  add_test(NAME api.wasm_validation COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/Integration/wasm_validation.py --bin $<TARGET_FILE_DIR:graphc>)
  set_tests_properties(api.wasm_validation PROPERTIES TIMEOUT 180)
  add_test(NAME api.wasm COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/Integration/wasm.py --bin $<TARGET_FILE_DIR:graphc>)
  set_tests_properties(api.wasm PROPERTIES TIMEOUT 180)
  add_test(NAME api.tensor_browser COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/Integration/tensor_browser.py --bin $<TARGET_FILE_DIR:graphc>)
  set_tests_properties(api.tensor_browser PROPERTIES TIMEOUT 180)
  add_test(NAME api.webgpu COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/Integration/webgpu.py --bin $<TARGET_FILE_DIR:graphc>)
  set_tests_properties(api.webgpu PROPERTIES TIMEOUT 180)
endif()
add_test(NAME api.invariants COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/invariants.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.invariants PROPERTIES TIMEOUT 180)
add_test(NAME api.backend_matrix COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/backend_matrix.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.backend_matrix PROPERTIES TIMEOUT 180)
add_test(NAME api.program_validation COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/program_validation.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.program_validation PROPERTIES TIMEOUT 180)
add_test(NAME api.task_validation COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/task_validation.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.task_validation PROPERTIES TIMEOUT 180)
add_test(NAME api.loop_validation COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/loop_validation.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.loop_validation PROPERTIES TIMEOUT 180)
add_test(NAME api.memory_validation COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/memory_validation.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.memory_validation PROPERTIES TIMEOUT 180)
add_test(NAME api.call_validation COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/call_validation.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.call_validation PROPERTIES TIMEOUT 180)
add_test(NAME api.io_validation COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/io_validation.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.io_validation PROPERTIES TIMEOUT 180)
add_test(NAME api.backend COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/backend.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.backend PROPERTIES TIMEOUT 180)
add_test(NAME api.translation COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/translation.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.translation PROPERTIES TIMEOUT 180)
add_test(NAME api.information_flow COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/information_flow.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.information_flow PROPERTIES TIMEOUT 180)
add_test(NAME api.temporal COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/temporal.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.temporal PROPERTIES TIMEOUT 180)
add_test(NAME api.crash_consistency COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/crash_consistency.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.crash_consistency PROPERTIES TIMEOUT 180)
add_test(NAME api.transactions COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/transactions.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.transactions PROPERTIES TIMEOUT 180)
add_test(NAME api.distributed COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/distributed.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.distributed PROPERTIES TIMEOUT 180)
add_test(NAME api.storage_proofs COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/storage_proofs.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.storage_proofs PROPERTIES TIMEOUT 180)
add_test(NAME api.structural_induction COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/structural_induction.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.structural_induction PROPERTIES TIMEOUT 180)
add_test(NAME api.tree_proofs COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/tree_proofs.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.tree_proofs PROPERTIES TIMEOUT 180)
add_test(NAME api.certificates COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/certificates.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.certificates PROPERTIES TIMEOUT 180)
add_test(NAME api.behavior COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/behavior.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.behavior PROPERTIES TIMEOUT 180)
add_test(NAME api.analysis_policy COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/analysis_policy.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.analysis_policy PROPERTIES TIMEOUT 180)
add_test(NAME api.adequacy COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/adequacy.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.adequacy PROPERTIES TIMEOUT 180)
add_test(NAME api.live_listener COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/live_listener.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.live_listener PROPERTIES TIMEOUT 180)
add_test(NAME api.checkpoint COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/checkpoint.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.checkpoint PROPERTIES TIMEOUT 180)
add_test(NAME api.live COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/live.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.live PROPERTIES TIMEOUT 180)
add_test(NAME api.pgo COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/pgo.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.pgo PROPERTIES TIMEOUT 180)
add_test(NAME api.tensor COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/tensor.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.tensor PROPERTIES TIMEOUT 180)
add_test(NAME api.replica_listener COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/replica_listener.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.replica_listener PROPERTIES TIMEOUT 180)
add_test(NAME api.deployment COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/deployment.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.deployment PROPERTIES TIMEOUT 180)
add_test(NAME api.release_bundle COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/release_bundle.py --bin $<TARGET_FILE_DIR:graphc> ${device_browser_options})
set_tests_properties(api.release_bundle PROPERTIES TIMEOUT 180)
add_test(NAME api.evidence_exchange COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/evidence_exchange.py --bin $<TARGET_FILE_DIR:graphc> ${device_browser_options})
set_tests_properties(api.evidence_exchange PROPERTIES TIMEOUT 180)
add_test(NAME api.device_validation COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/device_validation.py --bin $<TARGET_FILE_DIR:graphc> ${device_browser_options})
set_tests_properties(api.device_validation PROPERTIES TIMEOUT 180)
add_test(NAME api.gpu COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/gpu.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.gpu PROPERTIES TIMEOUT 180)
add_executable(graphc_device_fixture ../tools/graph-device/main.cpp Integration/DeviceFixture.cpp)
target_link_libraries(graphc_device_fixture PRIVATE graphc_graph)
target_compile_definitions(graphc_device_fixture PRIVATE GRAPHC_DEVICE_BACKEND="cuda")
graphc_query_version(graphc_device_fixture DEVICE "1-${GRAPHC_SANITIZE}" ${graphc_device_implementation_sources})
add_test(NAME api.device_workers COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/device_workers.py --bin $<TARGET_FILE:graphc>
  --fixture $<TARGET_FILE:graphc_device_fixture>)
set_tests_properties(api.device_workers PROPERTIES TIMEOUT 180)
add_test(NAME api.derivative_refresh COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/derivative_refresh.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.derivative_refresh PROPERTIES TIMEOUT 180)
add_test(NAME api.reverse_ad COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/reverse_ad.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.reverse_ad PROPERTIES TIMEOUT 180)
add_test(NAME api.differentiation COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/differentiation.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.differentiation PROPERTIES TIMEOUT 180)
add_test(NAME api.compound_laws COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/compound_laws.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.compound_laws PROPERTIES TIMEOUT 180)
add_test(NAME api.specializations COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/specializations.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.specializations PROPERTIES TIMEOUT 180)
add_test(NAME api.nested_flow COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/nested_flow.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.nested_flow PROPERTIES TIMEOUT 180)
add_test(NAME api.callbacks COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/callbacks.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.callbacks PROPERTIES TIMEOUT 180)
add_test(NAME api.checked_errors COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/checked_errors.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.checked_errors PROPERTIES TIMEOUT 180)
add_test(NAME api.flow COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/flow.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.flow PROPERTIES TIMEOUT 180)
add_test(NAME api.workspace COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/workspace.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.workspace PROPERTIES TIMEOUT 240)
add_test(NAME api.application COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/application.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.application PROPERTIES TIMEOUT 300)
add_test(NAME api.async_runtime COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/async_runtime.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.async_runtime PROPERTIES TIMEOUT 180)
add_test(NAME api.dispatch COMMAND ${Python3_EXECUTABLE} -B
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/dispatch_probe.py
  --bin $<TARGET_FILE_DIR:graphc> --expect concurrent)
set_tests_properties(api.dispatch PROPERTIES TIMEOUT 45)
add_test(NAME api.mcp_tasks COMMAND ${Python3_EXECUTABLE} -B
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/mcp_tasks_wire.py
  --bin $<TARGET_FILE_DIR:graphc> --expect tasks)
add_test(NAME api.verification_cohorts COMMAND ${Python3_EXECUTABLE} -B
  ${PROJECT_SOURCE_DIR}/benchmarks/verification_cohorts.py
  --bin $<TARGET_FILE_DIR:graphc> --expect cohort)
set_tests_properties(api.mcp_tasks PROPERTIES TIMEOUT 90)
set_tests_properties(api.verification_cohorts PROPERTIES TIMEOUT 240)
add_test(NAME api.tasks COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/tasks.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.tasks PROPERTIES TIMEOUT 180)
add_test(NAME api.input COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/input_bytes.py $<TARGET_FILE:graphc> $<TARGET_FILE:graph-mcp>
  ${PROJECT_SOURCE_DIR}/examples ${CMAKE_C_COMPILER})
add_test(NAME api.output COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/output.py $<TARGET_FILE:graphc> $<TARGET_FILE:graph-mcp>
  ${PROJECT_SOURCE_DIR}/examples ${CMAKE_C_COMPILER} ${CMAKE_CXX_COMPILER})
set_tests_properties(api.input api.output PROPERTIES TIMEOUT 180)
add_test(NAME api.upload COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/upload.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.upload PROPERTIES TIMEOUT 180)
add_test(NAME api.fixtures COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/fixtures.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.fixtures PROPERTIES TIMEOUT 240)
add_test(NAME api.semantic_merge COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/semantic_merge.py --bin $<TARGET_FILE_DIR:graphc>)
add_test(NAME example.refactor COMMAND ${Python3_EXECUTABLE}
  ${PROJECT_SOURCE_DIR}/examples/temperature_refactor.py --bin $<TARGET_FILE_DIR:graphc>)
add_test(NAME api.refactor COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/refactor.py --bin $<TARGET_FILE_DIR:graphc>)
add_test(NAME api.equivalence COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/equivalence.py --bin $<TARGET_FILE_DIR:graphc>)
add_test(NAME example.equivalence COMMAND ${Python3_EXECUTABLE}
  ${PROJECT_SOURCE_DIR}/examples/equivalence.py --bin $<TARGET_FILE_DIR:graphc>)
add_test(NAME invalidation.equivalence COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Invalidation/equivalence.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.equivalence example.equivalence invalidation.equivalence PROPERTIES TIMEOUT 180)
add_test(NAME invalidation.refactor COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Invalidation/refactor.py --bin $<TARGET_FILE_DIR:graphc>)
add_test(NAME api.structural_scale COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/structural_scale.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.structural_scale PROPERTIES TIMEOUT 240)
set_tests_properties(example.refactor api.refactor invalidation.refactor PROPERTIES TIMEOUT 180)
add_test(NAME api.expression_ids COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/expression_ids.py --bin $<TARGET_FILE_DIR:graphc>)
add_test(NAME example.semantic_merge COMMAND ${Python3_EXECUTABLE}
  ${PROJECT_SOURCE_DIR}/examples/semantic_merge.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.semantic_merge api.expression_ids example.semantic_merge PROPERTIES TIMEOUT 120)
add_test(NAME api.expressions COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/expressions.py $<TARGET_FILE:graphc> $<TARGET_FILE:graph-mcp>
  ${PROJECT_SOURCE_DIR}/examples)
add_test(NAME api.locations COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/locations.py $<TARGET_FILE:graphc> $<TARGET_FILE:graph-mcp>
  ${PROJECT_SOURCE_DIR}/examples)
add_test(NAME api.extract COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/extract.py $<TARGET_FILE:graph-mcp> ${PROJECT_SOURCE_DIR}/examples)
add_test(NAME api.smt COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/smt.py $<TARGET_FILE:graphc> $<TARGET_FILE:graph-mcp>
  ${PROJECT_SOURCE_DIR}/examples)
set_tests_properties(api.expressions api.locations api.extract api.smt PROPERTIES TIMEOUT 120)
add_test(NAME api.values COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/structures.py $<TARGET_FILE:graphc> $<TARGET_FILE:graph-mcp>
  ${PROJECT_SOURCE_DIR}/examples ${CMAKE_C_COMPILER} ${CMAKE_CXX_COMPILER})
add_test(NAME api.values_host COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/values_host.py $<TARGET_FILE:graphc> $<TARGET_FILE:graph-mcp>
  ${PROJECT_SOURCE_DIR}/examples ${CMAKE_C_COMPILER} ${CMAKE_CXX_COMPILER})
add_test(NAME api.extended_values COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/extended_values.py --bin $<TARGET_FILE_DIR:graphc>)
add_test(NAME api.memory COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/memory.py --bin $<TARGET_FILE_DIR:graphc>
  --cc ${CMAKE_C_COMPILER} --cxx ${CMAKE_CXX_COMPILER})
set_tests_properties(api.memory PROPERTIES TIMEOUT 240)
add_test(NAME acceptance.default_base64 COMMAND ${Python3_EXECUTABLE}
  ${PROJECT_SOURCE_DIR}/benchmarks/default_base64.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(acceptance.default_base64 PROPERTIES TIMEOUT 120)
add_test(NAME acceptance.byte_base64 COMMAND ${Python3_EXECUTABLE}
  ${PROJECT_SOURCE_DIR}/benchmarks/default_base64.py --byte-codec --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(acceptance.byte_base64 PROPERTIES TIMEOUT 120)
set(base64_sanitize_arg)
if(GRAPHC_SANITIZE)
  set(base64_sanitize_arg --sanitize)
endif()
add_test(NAME api.base64_runtime COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/base64_runtime.py --cc ${CMAKE_C_COMPILER}
  ${base64_sanitize_arg})
set_tests_properties(api.base64_runtime PROPERTIES TIMEOUT 120)
add_test(NAME api.conformance COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/conformance.py --bin $<TARGET_FILE_DIR:graphc> --cc ${CMAKE_C_COMPILER})
set_tests_properties(api.conformance PROPERTIES TIMEOUT 180)
add_test(NAME api.buffers COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/buffers.py --bin $<TARGET_FILE_DIR:graphc>
  --cc ${CMAKE_C_COMPILER})
set_tests_properties(api.buffers PROPERTIES TIMEOUT 240)
add_test(NAME api.capabilities COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/capabilities.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.capabilities PROPERTIES TIMEOUT 180)
add_test(NAME verification.numeric COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/numeric_values.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.values_host api.extended_values verification.numeric PROPERTIES TIMEOUT 180)
add_test(NAME api.layouts COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/layouts.py $<TARGET_FILE:graphc> $<TARGET_FILE:graph-mcp>
  ${PROJECT_SOURCE_DIR}/examples ${CMAKE_C_COMPILER})
add_test(NAME api.segments COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/segments.py $<TARGET_FILE:graphc> $<TARGET_FILE:graph-mcp>
  ${PROJECT_SOURCE_DIR}/examples)
set_tests_properties(api.values api.layouts api.segments PROPERTIES TIMEOUT 180)
if(NOT GRAPHC_SANITIZE)
  add_test(NAME sdk.install COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/Integration/install.py ${CMAKE_COMMAND}
    ${PROJECT_BINARY_DIR} ${PROJECT_SOURCE_DIR}/examples/native "$<CONFIG>"
    ${CMAKE_C_COMPILER} ${CMAKE_CXX_COMPILER}
    "${GRAPHC_Z3_INCLUDE}" "${GRAPHC_Z3_LIBRARY}")
  add_test(NAME sdk.certificates COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/Integration/certificate_install.py ${CMAKE_COMMAND}
    ${PROJECT_BINARY_DIR} $<TARGET_FILE_DIR:graphc> "$<CONFIG>"
    ${CMAKE_C_COMPILER} ${CMAKE_CXX_COMPILER})
  set_tests_properties(sdk.install sdk.certificates PROPERTIES TIMEOUT 180)
endif()
add_test(NAME api.sampling COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/sampling.py $<TARGET_FILE:graphc>
  $<TARGET_FILE:graph-mcp> ${PROJECT_SOURCE_DIR}/examples/sampled.json)
set_tests_properties(api.sampling PROPERTIES TIMEOUT 120)
add_test(NAME api.policy COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/policy.py $<TARGET_FILE:graphc>
  $<TARGET_FILE:graph-mcp> ${PROJECT_SOURCE_DIR}/examples)
set_tests_properties(api.policy PROPERTIES TIMEOUT 180)
add_test(NAME api.evidence COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/evidence.py $<TARGET_FILE:graphc>
  $<TARGET_FILE:graph-mcp> ${PROJECT_SOURCE_DIR}/examples)
set_tests_properties(api.evidence PROPERTIES TIMEOUT 120)
add_test(NAME verification.differential COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Verification/differential.py $<TARGET_FILE:graphc>)
set_tests_properties(verification.differential PROPERTIES TIMEOUT 240)
add_test(NAME verification.capacity COMMAND ${Python3_EXECUTABLE}
  ${PROJECT_SOURCE_DIR}/examples/capacity.py --bin $<TARGET_FILE_DIR:graph-mcp>)
set_tests_properties(verification.capacity PROPERTIES TIMEOUT 120)
add_test(NAME invalidation.programs COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Invalidation/programs.py $<TARGET_FILE:graph-mcp>)
add_test(NAME invalidation.semantic_merge COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Invalidation/semantic_merge.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(invalidation.semantic_merge PROPERTIES TIMEOUT 240)
add_test(NAME invalidation.structured COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Invalidation/structured.py $<TARGET_FILE:graph-mcp> --paged --optimized)
set_tests_properties(invalidation.programs invalidation.structured PROPERTIES TIMEOUT 240)
add_test(NAME api.compact_mcp COMMAND ${Python3_EXECUTABLE} -B
  ${PROJECT_SOURCE_DIR}/benchmarks/compact_mcp/run.py --bin $<TARGET_FILE_DIR:graph-mcp>)
add_test(NAME api.compact_mcp_errors COMMAND ${Python3_EXECUTABLE} -B
  ${PROJECT_SOURCE_DIR}/benchmarks/compact_mcp/test_channel.py --bin $<TARGET_FILE_DIR:graph-mcp>)
set_tests_properties(api.compact_mcp api.compact_mcp_errors PROPERTIES TIMEOUT 180)

add_test(NAME api.structured COMMAND ${Python3_EXECUTABLE}
  ${PROJECT_SOURCE_DIR}/examples/agent.py --bin $<TARGET_FILE_DIR:graph-mcp> --structured-only)
set_tests_properties(api.structured PROPERTIES TIMEOUT 120)
add_test(NAME api.runtime_profiles COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/runtime_profiles.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.runtime_profiles PROPERTIES TIMEOUT 180)
add_test(NAME api.frame_simd COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/frame_simd.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.frame_simd PROPERTIES TIMEOUT 180)
add_test(NAME api.local_byte_buffers COMMAND ${Python3_EXECUTABLE} -B
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/local_byte_buffers.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.local_byte_buffers PROPERTIES TIMEOUT 180)
add_test(NAME api.tuning COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/tuning.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.tuning PROPERTIES TIMEOUT 180)
add_test(NAME api.planning COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/planning.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.planning PROPERTIES TIMEOUT 180)
add_test(NAME api.inference COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/inference.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.inference PROPERTIES TIMEOUT 180)
add_test(NAME api.repair COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/repair.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.repair PROPERTIES TIMEOUT 180)
add_test(NAME api.mutation_test COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/mutation_test.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.mutation_test PROPERTIES TIMEOUT 180)
add_test(NAME api.hierarchy COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/hierarchy.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.hierarchy PROPERTIES TIMEOUT 180)
add_test(NAME api.wendy_float_proof COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/wendy_float_proof.py --bin $<TARGET_FILE_DIR:graph-mcp>)
set_tests_properties(api.wendy_float_proof PROPERTIES TIMEOUT 180)
add_test(NAME api.proof_coverage COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/proof_coverage.py --bin $<TARGET_FILE_DIR:graphc>)
set_tests_properties(api.proof_coverage PROPERTIES TIMEOUT 180)
add_test(NAME api.discovery COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/discovery.py $<TARGET_FILE:graphc>
  $<TARGET_FILE:graph-mcp> ${PROJECT_SOURCE_DIR}/examples)
set_tests_properties(api.discovery PROPERTIES TIMEOUT 120)
add_test(NAME cli.archive COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/Integration/archive.py $<TARGET_FILE:graphc>)
set_tests_properties(cli.archive PROPERTIES TIMEOUT 180)
