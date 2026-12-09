# Distributed under the Boost Software License, Version 1.0.
# See accompanying file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt

include(BoostTestJamfile OPTIONAL RESULT_VARIABLE HAVE_BOOST_TEST)

if(HAVE_BOOST_TEST)

boost_test_jamfile(FILE Jamfile.v2 LINK_LIBRARIES Boost::fiber Boost::fiber_numa)

endif()

if(BOOST_FIBER_ENABLE_URING)
  find_package(Threads REQUIRED)
  add_executable(test_work_stealing_uring test_work_stealing_uring.cpp)
  target_link_libraries(test_work_stealing_uring PRIVATE Boost::fiber Threads::Threads)
  add_test(NAME fiber_work_stealing_uring COMMAND test_work_stealing_uring)
  set_tests_properties(fiber_work_stealing_uring PROPERTIES TIMEOUT 30)
endif()
