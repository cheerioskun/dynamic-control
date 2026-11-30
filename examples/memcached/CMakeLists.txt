cmake_minimum_required(VERSION 3.20)
project(memcached_example LANGUAGES C CXX)

find_package(Threads REQUIRED)
set(DC_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." CACHE PATH "dynamic-control root")

add_subdirectory("${DC_ROOT}/runtime" "${CMAKE_CURRENT_BINARY_DIR}/runtime")
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
add_subdirectory("${DC_ROOT}/acc" "${CMAKE_CURRENT_BINARY_DIR}/acc")

# Zero-patch constructor agent linked into stock Memcached.
add_library(dc_agent STATIC
  dc_agent.cc
  "${DC_ROOT}/examples/closed_loop/perf_sampler.cc"
  "${DC_ROOT}/examples/closed_loop/policy.cc"
)
target_include_directories(dc_agent PRIVATE "${DC_ROOT}/examples/closed_loop")
target_compile_features(dc_agent PRIVATE cxx_std_17)
target_link_libraries(dc_agent PUBLIC dynamic_control acc)

# Open-loop Poisson Memcached ASCII client.
add_executable(mc_loadgen mc_loadgen.cc)
target_compile_features(mc_loadgen PRIVATE cxx_std_17)
target_link_libraries(mc_loadgen PRIVATE Threads::Threads)
