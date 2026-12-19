include(CMakePackageConfigHelpers)

set(graphc_exports "")
foreach(component Options Graph Query Exchange Semantics Dialect ABI Compiler Wire Runtime Certificates Verification API)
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
install(TARGETS ${graphc_exports} EXPORT GraphCTargets
  RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
  LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}"
  ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}")
install(DIRECTORY include/graphc DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
  FILES_MATCHING PATTERN "*.h" PATTERN "*.td")
install(DIRECTORY "${PROJECT_BINARY_DIR}/include/graphc/Dialect/Semantic"
  DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/graphc/Dialect"
  FILES_MATCHING PATTERN "*.h.inc" PATTERN "CMakeFiles" EXCLUDE)

set(graphc_package "${CMAKE_INSTALL_LIBDIR}/cmake/GraphC")
configure_package_config_file(cmake/GraphCConfig.cmake.in
  "${PROJECT_BINARY_DIR}/GraphCConfig.cmake" INSTALL_DESTINATION "${graphc_package}")
write_basic_package_version_file("${PROJECT_BINARY_DIR}/GraphCConfigVersion.cmake"
  COMPATIBILITY SameMinorVersion)
install(EXPORT GraphCTargets NAMESPACE GraphC:: DESTINATION "${graphc_package}")
install(FILES "${PROJECT_BINARY_DIR}/GraphCConfig.cmake"
  "${PROJECT_BINARY_DIR}/GraphCConfigVersion.cmake" cmake/GraphCToolchain.cmake
  DESTINATION "${graphc_package}")
