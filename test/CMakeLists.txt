# Distributed under the Boost Software License, Version 1.0.
# See accompanying file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt

# boost_test_jamfile() can not be used: it ignores the rules of Jamfile.v2, because they have
# the form '[ run source.cpp : ... ]'
include(BoostTest OPTIONAL RESULT_VARIABLE HAVE_BOOST_TEST)

if(HAVE_BOOST_TEST)

file(GLOB BOOST_FIBER_TESTS RELATIVE ${CMAKE_CURRENT_SOURCE_DIR} test_*.cpp)

# has its own main()
list(REMOVE_ITEM BOOST_FIBER_TESTS test_exit.cpp)
boost_test(SOURCES test_exit.cpp LINK_LIBRARIES Boost::fiber)

# The other tests define init_unit_test_suite(). It is called by the main() of Boost.Test, which
# only belongs to the static library.
if(NOT BUILD_SHARED_LIBS)

  set(BOOST_FIBER_TEST_LIBRARIES Boost::fiber Boost::fiber_asio Boost::chrono Boost::thread Boost::unit_test_framework)

  if(WIN32)
    # sockets of Boost.Asio
    list(APPEND BOOST_FIBER_TEST_LIBRARIES ws2_32 mswsock)
  endif()

  foreach(BOOST_FIBER_TEST IN LISTS BOOST_FIBER_TESTS)
    boost_test(SOURCES ${BOOST_FIBER_TEST} LINK_LIBRARIES ${BOOST_FIBER_TEST_LIBRARIES})
  endforeach()

endif()

endif()
