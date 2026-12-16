# Resolve dependencies in the consuming project. No path to a build machine,
# source checkout or previous install prefix belongs in the export.
if(TARGET GraphC::LLVM)
  return()
endif()
find_path(GRAPHC_SODIUM_INCLUDE NAMES sodium.h HINTS /opt/homebrew/opt/libsodium/include REQUIRED)
find_library(GRAPHC_SODIUM_LIBRARY NAMES sodium HINTS /opt/homebrew/opt/libsodium/lib REQUIRED)
find_path(GRAPHC_Z3_INCLUDE NAMES z3++.h HINTS /opt/homebrew/opt/z3/include REQUIRED)
find_library(GRAPHC_Z3_LIBRARY NAMES z3 HINTS /opt/homebrew/opt/z3/lib REQUIRED)

add_library(GraphC::Sodium UNKNOWN IMPORTED)
set_target_properties(GraphC::Sodium PROPERTIES
  IMPORTED_LOCATION "${GRAPHC_SODIUM_LIBRARY}"
  INTERFACE_INCLUDE_DIRECTORIES "${GRAPHC_SODIUM_INCLUDE}")
add_library(GraphC::Z3 UNKNOWN IMPORTED)
set_target_properties(GraphC::Z3 PROPERTIES
  IMPORTED_LOCATION "${GRAPHC_Z3_LIBRARY}"
  INTERFACE_INCLUDE_DIRECTORIES "${GRAPHC_Z3_INCLUDE}")

# A single shared LLVM avoids registering globals in multiple runtimes.
add_library(GraphC::LLVM INTERFACE IMPORTED)
target_include_directories(GraphC::LLVM SYSTEM INTERFACE ${LLVM_INCLUDE_DIRS})
target_link_libraries(GraphC::LLVM INTERFACE LLVM)
add_library(GraphC::MLIR INTERFACE IMPORTED)
target_include_directories(GraphC::MLIR SYSTEM INTERFACE ${MLIR_INCLUDE_DIRS})
target_link_libraries(GraphC::MLIR INTERFACE MLIR GraphC::LLVM)
