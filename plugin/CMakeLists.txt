cmake_minimum_required(VERSION 3.20)
project(dynamic_control_plugin LANGUAGES C CXX)

find_package(LLVM REQUIRED CONFIG)
message(STATUS "Building DynamicControlPlugin against LLVM ${LLVM_PACKAGE_VERSION} (${LLVM_DIR})")

add_library(DynamicControlPlugin MODULE DynamicControlPlugin.cpp)
set_target_properties(DynamicControlPlugin PROPERTIES
  CXX_STANDARD 17
  CXX_STANDARD_REQUIRED ON
  CXX_EXTENSIONS OFF
  PREFIX ""
)

target_include_directories(DynamicControlPlugin SYSTEM PRIVATE ${LLVM_INCLUDE_DIRS})
separate_arguments(LLVM_DEFINITIONS_LIST NATIVE_COMMAND ${LLVM_DEFINITIONS})
target_compile_definitions(DynamicControlPlugin PRIVATE ${LLVM_DEFINITIONS_LIST})

if(NOT LLVM_ENABLE_RTTI)
  target_compile_options(DynamicControlPlugin PRIVATE -fno-rtti)
endif()

if(APPLE)
  # Resolve LLVM symbols from the host clang/opt binary to avoid duplicate
  # static registrations (e.g. cl::opt).
  target_link_options(DynamicControlPlugin PRIVATE -undefined dynamic_lookup)
endif()
