# Distributed under the Boost Software License, Version 1.0.
cmake_minimum_required(VERSION 3.13)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  project(boost_fiber_pthread_preload LANGUAGES CXX)
  find_package(Boost CONFIG REQUIRED COMPONENTS context)
  set(headers Boost::headers)
  find_path(BOOST_FIBER_URING_INCLUDE_DIR liburing.h)
  find_library(BOOST_FIBER_URING_LIBRARY uring)
  include(../src/sources.cmake)
else()
  set(headers Boost::assert Boost::config Boost::core Boost::intrusive Boost::predef Boost::smart_ptr)
endif()
if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux" OR NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64)$")
  message(FATAL_ERROR "The pthread preload currently supports Linux x86-64 with glibc")
endif()
find_package(Threads REQUIRED)
get_filename_component(fiber_root "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
set(private_sources "${fiber_root}/src/algo/work_stealing_uring.cpp")
foreach(src IN LISTS boost_fiber_core_sources)
  list(APPEND private_sources "${fiber_root}/${src}")
endforeach()

# Keep an isolated copy of the scheduler: its own native pool locks must
# never resolve to the application's interposed mutex operations.
add_library(boost_fiber_preload SHARED hooks.cpp runtime.cpp sync.cpp io.cpp tls.cpp ${private_sources})
target_include_directories(boost_fiber_preload PRIVATE
  "${fiber_root}/include" "${BOOST_FIBER_URING_INCLUDE_DIR}")
target_compile_features(boost_fiber_preload PRIVATE cxx_std_11)
target_compile_definitions(boost_fiber_preload PRIVATE BOOST_FIBERS_PTHREAD_PRELOAD BOOST_FIBERS_NO_LIB BOOST_FIBERS_STATIC_LINK)
target_link_libraries(boost_fiber_preload PRIVATE Boost::context ${headers} Threads::Threads
  ${CMAKE_DL_LIBS} ${BOOST_FIBER_URING_LIBRARY})
set_target_properties(boost_fiber_preload PROPERTIES
  VISIBILITY_INLINES_HIDDEN YES
  LINK_FLAGS "-Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/exports.map,--wrap=pthread_mutex_lock,--wrap=pthread_mutex_unlock,--wrap=sched_yield,--wrap=close"
  LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/exports.map")

add_executable(preload_threads_example ../examples/preload_threads.cpp)
target_compile_features(preload_threads_example PRIVATE cxx_std_11)
target_link_libraries(preload_threads_example PRIVATE Threads::Threads)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  include(CTest)
endif()
if(BUILD_TESTING)
  add_executable(test_pthread_preload ../test/test_pthread_preload.cpp)
  target_compile_features(test_pthread_preload PRIVATE cxx_std_11)
  target_link_libraries(test_pthread_preload PRIVATE Threads::Threads)
  add_test(NAME pthread_preload_detached_exit COMMAND ${CMAKE_COMMAND} -E env
    LD_PRELOAD=$<TARGET_FILE:boost_fiber_preload> FIBER_WORKERS=1 $<TARGET_FILE:test_pthread_preload> detach)
  set_tests_properties(pthread_preload_detached_exit PROPERTIES TIMEOUT 5)
  add_test(NAME pthread_preload_join_at_exit COMMAND ${CMAKE_COMMAND} -E env
    LD_PRELOAD=$<TARGET_FILE:boost_fiber_preload> FIBER_WORKERS=1 $<TARGET_FILE:test_pthread_preload> atexit)
  set_tests_properties(pthread_preload_join_at_exit PROPERTIES TIMEOUT 5)
  add_test(NAME pthread_preload_native COMMAND test_pthread_preload 25)
  add_executable(test_preload_io ../test/test_preload_io.cpp)
  target_compile_features(test_preload_io PRIVATE cxx_std_11)
  target_link_libraries(test_preload_io PRIVATE Threads::Threads)
  add_executable(test_preload_tls ../test/test_preload_tls.cpp)
  target_compile_features(test_preload_tls PRIVATE cxx_std_11)
  target_link_libraries(test_preload_tls PRIVATE Threads::Threads)
  foreach(workers IN ITEMS 1 4)
    add_test(NAME test_preload_tls_workers_${workers}
      COMMAND ${CMAKE_COMMAND} -E env LD_PRELOAD=$<TARGET_FILE:boost_fiber_preload>
      FIBER_WORKERS=${workers} FIBER_DONOR_TLS=1 $<TARGET_FILE:test_preload_tls>)
    set_tests_properties(test_preload_tls_workers_${workers} PROPERTIES TIMEOUT 20)
    foreach(target IN ITEMS test_pthread_preload preload_threads_example test_preload_io)
      add_test(NAME ${target}_workers_${workers}
        COMMAND ${CMAKE_COMMAND} -E env LD_PRELOAD=$<TARGET_FILE:boost_fiber_preload>
        FIBER_WORKERS=${workers} $<TARGET_FILE:${target}> ${workers})
      set_tests_properties(${target}_workers_${workers} PROPERTIES TIMEOUT 20)
    endforeach()
  endforeach()
endif()
