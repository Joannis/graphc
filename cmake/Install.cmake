include(CMakePackageConfigHelpers)

set(graphc_exports "")
foreach(component Options Graph Query Exchange Semantics Dialect ABI Compiler Wire Bindings Runtime Certificates Verification API)
  string(TOLOWER "${component}" lower)
  set_target_properties(graphc_${lower} PROPERTIES EXPORT_NAME "${component}")
  list(APPEND graphc_exports graphc_${lower})
endforeach()
set_target_properties(graphc PROPERTIES EXPORT_NAME cli)
set_target_properties(graph-mcp PROPERTIES EXPORT_NAME mcp)
set_target_properties(graph-opt PROPERTIES EXPORT_NAME opt)
set_target_properties(graph-runner PROPERTIES EXPORT_NAME runner)
set_target_properties(graph-proof PROPERTIES EXPORT_NAME proof)
list(APPEND graphc_exports graphc graph-mcp graph-opt graph-runner graph-proof)

if(APPLE)
  set(graphc_origin "@loader_path")
else()
  set(graphc_origin "$ORIGIN")
endif()
set_target_properties(${graphc_exports} PROPERTIES
  INSTALL_RPATH "${graphc_origin};${graphc_origin}/../${CMAKE_INSTALL_LIBDIR}"
  INSTALL_RPATH_USE_LINK_PATH TRUE)
if(graphc_device_targets)
  set_property(TARGET ${graphc_device_targets} APPEND PROPERTY INSTALL_RPATH
    "${graphc_origin};${graphc_origin}/../${CMAKE_INSTALL_LIBDIR}")
  set_target_properties(${graphc_device_targets} PROPERTIES INSTALL_RPATH_USE_LINK_PATH TRUE)
  install(TARGETS ${graphc_device_targets} RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
endif()
# The proof checker needs graph values and the type checker, independently of
# the compiler, execution worker, evidence exchange and proof producer.
set(graphc_proof_exports graphc_options graphc_graph graphc_query graphc_semantics
  graphc_wire graphc_certificates graph-proof)
list(REMOVE_ITEM graphc_exports ${graphc_proof_exports})
install(TARGETS ${graphc_proof_exports} EXPORT GraphCCertificateTargets
  RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}" COMPONENT Certificates
  LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}" COMPONENT Certificates
  ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}" COMPONENT Certificates)
install(DIRECTORY include/graphc/Graph include/graphc/Query include/graphc/Semantics
  DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/graphc" COMPONENT Certificates
  FILES_MATCHING PATTERN "*.h")
install(FILES include/graphc/API/JSON.h
  DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/graphc/API" COMPONENT Certificates)
install(FILES include/graphc/Verification/Certificate.h
  DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/graphc/Verification" COMPONENT Certificates)

install(TARGETS ${graphc_exports} EXPORT GraphCTargets
  RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
  LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}"
  ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}")
install(DIRECTORY include/graphc DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
  FILES_MATCHING PATTERN "*.h" PATTERN "*.td"
  PATTERN "Graph" EXCLUDE PATTERN "Query" EXCLUDE PATTERN "Semantics" EXCLUDE
  PATTERN "API/JSON.h" EXCLUDE PATTERN "Verification/Certificate.h" EXCLUDE)
install(DIRECTORY "${PROJECT_BINARY_DIR}/include/graphc/Dialect/Semantic"
  DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/graphc/Dialect"
  FILES_MATCHING PATTERN "*.h.inc" PATTERN "CMakeFiles" EXCLUDE)

set(graphc_package "${CMAKE_INSTALL_LIBDIR}/cmake/GraphC")
configure_package_config_file(cmake/GraphCConfig.cmake.in
  "${PROJECT_BINARY_DIR}/GraphCConfig.cmake" INSTALL_DESTINATION "${graphc_package}")
write_basic_package_version_file("${PROJECT_BINARY_DIR}/GraphCConfigVersion.cmake"
  COMPATIBILITY SameMinorVersion)
install(EXPORT GraphCTargets NAMESPACE GraphC:: DESTINATION "${graphc_package}")
install(FILES cmake/GraphCToolchain.cmake DESTINATION "${graphc_package}")
install(EXPORT GraphCCertificateTargets NAMESPACE GraphC:: DESTINATION "${graphc_package}"
  COMPONENT Certificates)
install(FILES "${PROJECT_BINARY_DIR}/GraphCConfig.cmake"
  "${PROJECT_BINARY_DIR}/GraphCConfigVersion.cmake" cmake/GraphCLLVM.cmake
  DESTINATION "${graphc_package}" COMPONENT Certificates)
