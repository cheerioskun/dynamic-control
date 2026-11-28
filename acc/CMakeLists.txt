cmake_minimum_required(VERSION 3.20)
project(acc LANGUAGES C CXX)

include(CTest)
find_package(Threads REQUIRED)

add_library(acc STATIC
  src/acc_controller.cc
  src/acc_semaphore.cc
  src/acc_sensor.cc
)
target_include_directories(acc PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(acc PUBLIC cxx_std_17)
target_link_libraries(acc PUBLIC Threads::Threads)

add_executable(acc_membw_smoke tools/membw_smoke.cc)
target_link_libraries(acc_membw_smoke PRIVATE acc)

if(BUILD_TESTING)
  add_executable(acc_controller_test tests/controller_test.cc)
  target_link_libraries(acc_controller_test PRIVATE acc)
  add_test(NAME acc_controller COMMAND acc_controller_test)

  add_executable(acc_semaphore_test tests/semaphore_test.cc)
  target_link_libraries(acc_semaphore_test PRIVATE acc)
  add_test(NAME acc_semaphore COMMAND acc_semaphore_test)
endif()
