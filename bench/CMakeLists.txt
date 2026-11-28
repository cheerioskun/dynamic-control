set(DC_CLANG "" CACHE FILEPATH "Clang++ used to compile benchmark targets with the pass plugin")
set(DC_PLUGIN "${PROJECT_SOURCE_DIR}/build/plugin/DynamicControlPlugin.so" CACHE FILEPATH
    "Path to DynamicControlPlugin.so")
option(DC_LTO "Build targets, harness, and runtime with full LTO (use DC_CLANG as CXX)" OFF)
option(DC_BUILD_XRAY "Build the optional LLVM XRay comparison benchmark when supported" ON)

if(NOT DC_CLANG)
  find_program(DC_CLANG NAMES clang++ PATHS "${PROJECT_SOURCE_DIR}/build/llvm/bin")
endif()
if(NOT EXISTS "${DC_CLANG}")
  message(FATAL_ERROR "clang++ not found; install clang or set DC_CLANG")
endif()
if(NOT EXISTS "${DC_PLUGIN}")
  message(FATAL_ERROR "DynamicControlPlugin not found at ${DC_PLUGIN}; run make plugin first")
endif()

include(FetchContent)
set(BENCHMARK_ENABLE_TESTING OFF CACHE BOOL "" FORCE)
set(BENCHMARK_ENABLE_GTEST_TESTS OFF CACHE BOOL "" FORCE)
set(BENCHMARK_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
set(BENCHMARK_ENABLE_WERROR OFF CACHE BOOL "" FORCE)
FetchContent_Declare(googlebenchmark
  URL https://github.com/google/benchmark/archive/refs/tags/v1.10.0.tar.gz
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_MakeAvailable(googlebenchmark)

# Compile plain_target.cc without the plugin and targets.cc with the plugin
# using the same Clang compiler and flags for an apples-to-apples baseline.
set(common_target_flags -std=c++17 -O2 -fno-exceptions -fno-lto)
if(DC_LTO)
  list(REMOVE_ITEM common_target_flags -fno-lto)
  list(APPEND common_target_flags -flto=full)
endif()
if(APPLE)
  execute_process(COMMAND xcrun --show-sdk-path OUTPUT_VARIABLE dc_sdk
                  OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
  list(APPEND common_target_flags -isysroot "${dc_sdk}")
endif()

set(plain_object "${CMAKE_CURRENT_BINARY_DIR}/plain_target.o")
add_custom_command(OUTPUT "${plain_object}"
  COMMAND "${DC_CLANG}" ${common_target_flags}
          -c "${CMAKE_CURRENT_SOURCE_DIR}/plain_target.cc" -o "${plain_object}"
  DEPENDS plain_target.cc "${DC_CLANG}"
  VERBATIM)

set(target_object "${CMAKE_CURRENT_BINARY_DIR}/targets.o")
add_custom_command(OUTPUT "${target_object}"
  COMMAND "${CMAKE_COMMAND}" -E env DC_MIN_INSTS=1
          "${DC_CLANG}" ${common_target_flags}
          "-fpass-plugin=${DC_PLUGIN}"
          -c "${CMAKE_CURRENT_SOURCE_DIR}/targets.cc" -o "${target_object}"
  DEPENDS targets.cc "${DC_CLANG}" "${DC_PLUGIN}"
  VERBATIM)

set_source_files_properties("${plain_object}" "${target_object}"
  PROPERTIES GENERATED TRUE EXTERNAL_OBJECT TRUE)
add_executable(dc_bench bench.cc empty_hooks.cc "${plain_object}" "${target_object}")
set_target_properties(dc_bench PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}"
  INTERPROCEDURAL_OPTIMIZATION FALSE)
target_link_libraries(dc_bench PRIVATE dynamic_control benchmark::benchmark)
if(DC_LTO)
  target_compile_options(dynamic_control PRIVATE -flto=full)
  target_compile_options(dc_bench PRIVATE -flto=full)
  target_link_options(dc_bench PRIVATE -flto=full)
  get_filename_component(dc_tools "${DC_CLANG}" DIRECTORY)
  if(APPLE)
    target_link_options(dc_bench PRIVATE "-Wl,-lto_library,${dc_tools}/../lib/libLTO.dylib")
  else()
    target_link_options(dc_bench PRIVATE "-fuse-ld=${dc_tools}/ld.lld")
  endif()
endif()

# Optional LLVM XRay comparison benchmark (requires compiler-rt XRay runtime, e.g. Linux).
if(DC_BUILD_XRAY AND NOT APPLE)
  set(xray_probe_src "${CMAKE_CURRENT_BINARY_DIR}/xray_probe.cc")
  set(xray_probe_bin "${CMAKE_CURRENT_BINARY_DIR}/xray_probe")
  file(WRITE "${xray_probe_src}"
    "#include <xray/xray_interface.h>\n"
    "[[clang::xray_always_instrument]] int f(int x) { return x + 1; }\n"
    "int main() { return __xray_unpatch() == XRayPatchingStatus::SUCCESS ? 0 : 1; }\n")
  execute_process(
    COMMAND "${DC_CLANG}" -std=c++17 -O2 -fxray-instrument -fxray-instruction-threshold=1
            "${xray_probe_src}" -o "${xray_probe_bin}"
    RESULT_VARIABLE xray_probe_rc
    OUTPUT_QUIET ERROR_QUIET)
  if(xray_probe_rc EQUAL 0)
    message(STATUS "LLVM XRay runtime detected; building dc_xray_bench")
    set(xray_target_obj "${CMAKE_CURRENT_BINARY_DIR}/xray_targets.o")
    set(xray_bench_bin "${PROJECT_BINARY_DIR}/dc_xray_bench")
    add_custom_command(OUTPUT "${xray_target_obj}"
      COMMAND "${DC_CLANG}" -std=c++17 -O2 -fno-exceptions -fno-lto
              -fxray-instrument -fxray-instruction-threshold=1
              -c "${CMAKE_CURRENT_SOURCE_DIR}/xray_targets.cc" -o "${xray_target_obj}"
      DEPENDS xray_targets.cc "${DC_CLANG}"
      VERBATIM)
    add_custom_command(OUTPUT "${xray_bench_bin}"
      COMMAND "${DC_CLANG}" -std=c++17 -O2 -pthread -fxray-instrument
              "-I$<TARGET_PROPERTY:benchmark::benchmark,INTERFACE_INCLUDE_DIRECTORIES>"
              "${CMAKE_CURRENT_SOURCE_DIR}/xray_bench.cc" "${xray_target_obj}"
              "$<TARGET_FILE:benchmark::benchmark>" -o "${xray_bench_bin}"
      DEPENDS xray_bench.cc "${xray_target_obj}" benchmark::benchmark "${DC_CLANG}"
      VERBATIM)
    add_custom_target(dc_xray_bench ALL DEPENDS "${xray_bench_bin}")
  else()
    message(STATUS "LLVM XRay runtime not available for ${DC_CLANG}; skipping dc_xray_bench")
  endif()
endif()
