
//          Copyright Oliver Kowalke 2026.
// Distributed under the Boost Software License, Version 1.0.
//    (See accompanying file LICENSE_1_0.txt or copy at
//          http://www.boost.org/LICENSE_1_0.txt)

#ifndef BOOST_FIBERS_NUMA_FAKE_DISTANCE_H
#define BOOST_FIBERS_NUMA_FAKE_DISTANCE_H

#include <algorithm>
#include <cstdint>
#include <vector>

#include "boost/fiber/numa/topology.hpp"

namespace boost {
namespace fibers {
namespace numa {

// Used if the operating system does not provide the distances. The index in the array is the
// ID of a node, but the IDs do not have to start with 0 and they might have gaps.
inline
void fake_distance( std::vector< node > & topo) {
    std::uint32_t max_id = 0;
    for ( node const& n : topo) {
        max_id = (std::max)( max_id, n.id);
    }
    for ( node & n : topo) {
        n.distance.assign( max_id + 1, 20);
        n.distance[n.id] = 10;
    }
}

}}}

#endif // BOOST_FIBERS_NUMA_FAKE_DISTANCE_H
