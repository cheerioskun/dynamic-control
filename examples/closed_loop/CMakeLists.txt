cmake_minimum_required(VERSION 3.20)
project(closed_loop_example LANGUAGES C CXX)

set(DC_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." CACHE PATH "dynamic-control root")
set(DC_CLANG "" CACHE FILEPATH "Clang++ used to compile workers.cc with the pass plugin")
set(DC_PLUGIN "${DC_ROOT}/build/plugin/DynamicControlPlugin.so" CACHE FILEPATH
    "Path to DynamicControlPlugin.so")

if(NOT DC_CLANG)
  find_program(DC_CLANG NAMES clang++ PATHS "${DC_ROOT}/build/llvm/bin")
endif()
if(NOT EXISTS "${DC_CLANG}")
  message(FATAL_ERROR "clang++ not found; install clang or set DC_CLANG")
endif()
if(NOT EXISTS "${DC_PLUGIN}")
  message(FATAL_ERROR "DynamicControlPlugin not found at ${DC_PLUGIN}; run make plugin first")
endif()

add_subdirectory("${DC_ROOT}/runtime" "${CMAKE_CURRENT_BINARY_DIR}/runtime")
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
add_subdirectory("${DC_ROOT}/acc" "${CMAKE_CURRENT_BINARY_DIR}/acc")

set(worker_flags -std=c++17 -O2 -fno-exceptions "-fpass-plugin=${DC_PLUGIN}")
if(APPLE)
  execute_process(COMMAND xcrun --show-sdk-path OUTPUT_VARIABLE dc_sdk
                  OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
  list(APPEND worker_flags -isysroot "${dc_sdk}")
endif()

set(workers_obj "${CMAKE_CURRENT_BINARY_DIR}/workers.o")
add_custom_command(OUTPUT "${workers_obj}"
  COMMAND "${DC_CLANG}" ${worker_flags}
          -c "${CMAKE_CURRENT_SOURCE_DIR}/workers.cc" -o "${workers_obj}"
  DEPENDS workers.cc "${DC_CLANG}" "${DC_PLUGIN}"
  VERBATIM)
set_source_files_properties("${workers_obj}" PROPERTIES GENERATED TRUE EXTERNAL_OBJECT TRUE)

add_executable(closed_loop_demo main.cc perf_sampler.cc policy.cc "${workers_obj}")
target_compile_features(closed_loop_demo PRIVATE cxx_std_17)
target_link_libraries(closed_loop_demo PRIVATE dynamic_control acc)
