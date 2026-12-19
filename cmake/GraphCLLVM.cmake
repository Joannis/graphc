# A single shared LLVM avoids registering globals in multiple runtimes.
if(NOT TARGET GraphC::LLVM)
  add_library(GraphC::LLVM INTERFACE IMPORTED)
  target_include_directories(GraphC::LLVM SYSTEM INTERFACE ${LLVM_INCLUDE_DIRS})
  target_link_libraries(GraphC::LLVM INTERFACE LLVM)
endif()
