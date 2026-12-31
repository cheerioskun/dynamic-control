set(SHUNT_CLANG "" CACHE FILEPATH "Clang++ used to compile benchmark targets with the pass plugin")
set(SHUNT_PLUGIN "${PROJECT_SOURCE_DIR}/build/plugin/ShuntPlugin.so" CACHE FILEPATH
    "Path to ShuntPlugin.so")
option(SHUNT_LTO "Build targets, harness, and runtime with full LTO (use SHUNT_CLANG as CXX)" OFF)
option(SHUNT_BUILD_XRAY "Build the optional LLVM XRay comparison benchmark when supported" ON)

if(NOT SHUNT_CLANG)
  find_program(SHUNT_DEFAULT_CLANG NAMES clang++ PATHS "${PROJECT_SOURCE_DIR}/build/llvm/bin")
  set(SHUNT_CLANG "${SHUNT_DEFAULT_CLANG}")
endif()
if(NOT EXISTS "${SHUNT_CLANG}")
  message(FATAL_ERROR "clang++ not found; install clang or set SHUNT_CLANG")
endif()
if(NOT EXISTS "${SHUNT_PLUGIN}")
  message(FATAL_ERROR "ShuntPlugin not found at ${SHUNT_PLUGIN}; run make plugin first")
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
if(SHUNT_LTO)
  list(REMOVE_ITEM common_target_flags -fno-lto)
  list(APPEND common_target_flags -flto=full)
endif()
if(APPLE)
  execute_process(COMMAND xcrun --show-sdk-path OUTPUT_VARIABLE shunt_sdk
                  OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
  list(APPEND common_target_flags -isysroot "${shunt_sdk}")
endif()

set(plain_object "${CMAKE_CURRENT_BINARY_DIR}/plain_target.o")
add_custom_command(OUTPUT "${plain_object}"
  COMMAND "${SHUNT_CLANG}" ${common_target_flags}
          -c "${CMAKE_CURRENT_SOURCE_DIR}/plain_target.cc" -o "${plain_object}"
  DEPENDS plain_target.cc "${SHUNT_CLANG}"
  VERBATIM)

set(target_object "${CMAKE_CURRENT_BINARY_DIR}/targets.o")
add_custom_command(OUTPUT "${target_object}"
  COMMAND "${CMAKE_COMMAND}" -E env SHUNT_MIN_INSTS=1
          "${SHUNT_CLANG}" ${common_target_flags}
          "-fpass-plugin=${SHUNT_PLUGIN}"
          -c "${CMAKE_CURRENT_SOURCE_DIR}/targets.cc" -o "${target_object}"
  DEPENDS targets.cc "${SHUNT_CLANG}" "${SHUNT_PLUGIN}"
  VERBATIM)

set_source_files_properties("${plain_object}" "${target_object}"
  PROPERTIES GENERATED TRUE EXTERNAL_OBJECT TRUE)
add_executable(shunt_bench bench.cc empty_hooks.cc "${plain_object}" "${target_object}")
set_target_properties(shunt_bench PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}"
  INTERPROCEDURAL_OPTIMIZATION FALSE)
target_link_libraries(shunt_bench PRIVATE shunt benchmark::benchmark)
target_compile_options(shunt_bench PRIVATE -O2)
target_compile_definitions(shunt_bench PRIVATE NDEBUG)
if(SHUNT_LTO)
  target_compile_options(shunt PRIVATE -flto=full)
  target_compile_options(shunt_bench PRIVATE -flto=full)
  target_link_options(shunt_bench PRIVATE -flto=full)
  get_filename_component(shunt_tools "${SHUNT_CLANG}" DIRECTORY)
  if(APPLE)
    target_link_options(shunt_bench PRIVATE "-Wl,-lto_library,${shunt_tools}/../lib/libLTO.dylib")
  else()
    target_link_options(shunt_bench PRIVATE "-fuse-ld=${shunt_tools}/ld.lld")
  endif()
endif()

# Optional LLVM XRay comparison benchmark (requires compiler-rt XRay runtime, e.g. Linux).
if(SHUNT_BUILD_XRAY AND NOT APPLE)
  set(xray_probe_src "${CMAKE_CURRENT_BINARY_DIR}/xray_probe.cc")
  set(xray_probe_bin "${CMAKE_CURRENT_BINARY_DIR}/xray_probe")
  file(WRITE "${xray_probe_src}"
    "#include <xray/xray_interface.h>\n"
    "[[clang::xray_always_instrument]] int f(int x) { return x + 1; }\n"
    "int main() { return __xray_unpatch() == XRayPatchingStatus::SUCCESS ? 0 : 1; }\n")
  execute_process(
    COMMAND "${SHUNT_CLANG}" -std=c++17 -O2 -fxray-instrument -fxray-instruction-threshold=1
            "${xray_probe_src}" -o "${xray_probe_bin}"
    RESULT_VARIABLE xray_probe_rc
    OUTPUT_QUIET ERROR_QUIET)
  if(xray_probe_rc EQUAL 0)
    message(STATUS "LLVM XRay runtime detected; building shunt_xray_bench")
    set(xray_target_obj "${CMAKE_CURRENT_BINARY_DIR}/xray_targets.o")
    set(xray_bench_bin "${PROJECT_BINARY_DIR}/shunt_xray_bench")
    add_custom_command(OUTPUT "${xray_target_obj}"
      COMMAND "${SHUNT_CLANG}" -std=c++17 -O2 -fno-exceptions -fno-lto
              -fxray-instrument -fxray-instruction-threshold=1
              -c "${CMAKE_CURRENT_SOURCE_DIR}/xray_targets.cc" -o "${xray_target_obj}"
      DEPENDS xray_targets.cc "${SHUNT_CLANG}"
      VERBATIM)
    add_custom_command(OUTPUT "${xray_bench_bin}"
      COMMAND "${SHUNT_CLANG}" -std=c++17 -O2 -DNDEBUG -pthread -fxray-instrument
              "-I$<TARGET_PROPERTY:benchmark::benchmark,INTERFACE_INCLUDE_DIRECTORIES>"
              "${CMAKE_CURRENT_SOURCE_DIR}/xray_bench.cc" "${xray_target_obj}"
              "$<TARGET_FILE:benchmark::benchmark>" -o "${xray_bench_bin}"
      DEPENDS xray_bench.cc "${xray_target_obj}" benchmark::benchmark "${SHUNT_CLANG}"
      VERBATIM)
    add_custom_target(shunt_xray_bench ALL DEPENDS "${xray_bench_bin}")
  else()
    message(STATUS "LLVM XRay runtime not available for ${SHUNT_CLANG}; skipping shunt_xray_bench")
  endif()
endif()
