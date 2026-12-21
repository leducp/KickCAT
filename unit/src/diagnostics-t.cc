#include "kickcat/Diagnostics.h"
#include <gtest/gtest.h>
#include <cstring>

using namespace kickcat;

namespace
{
    std::unordered_map<uint16_t, uint16_t> parents(std::unordered_map<uint16_t, TopologyLink> const& topology)
    {
        std::unordered_map<uint16_t, uint16_t> result;
        for (auto const& [address, link] : topology)
        {
            result[address] = link.parent;
        }
        return result;
    }

    bool anyAmbiguous(std::unordered_map<uint16_t, TopologyLink> const& topology)
    {
        for (auto const& [address, link] : topology)
        {
            if (link.ambiguous)
            {
                return true;
            }
        }
        return false;
    }
}

void setOpenPorts(Slave& slave, std::vector<int> ports)
{
    std::memset(&slave.dl_status, 0, sizeof(DLStatus));
    for (int p : ports)
    {
        if (p == 0) { slave.dl_status.COM_port0 = 1; }
        if (p == 1) { slave.dl_status.COM_port1 = 1; }
        if (p == 2) { slave.dl_status.COM_port2 = 1; }
        if (p == 3) { slave.dl_status.COM_port3 = 1; }
    }
}

TEST(Diagnostics, get_topology)
{
    std::unordered_map<uint16_t, uint16_t> expected_map;
    std::vector<uint16_t> parent_of;
    std::vector<Slave> slaves(5);

    for (uint16_t i = 0; i < 5; ++i)
    {
        slaves[i].address = i;
    }

    // Case 1 : line ( 0 - 1 - 2 - 3 - 4)
    parent_of = {0, 0, 1, 2, 3};

    setOpenPorts(slaves[0], {0, 1});
    setOpenPorts(slaves[1], {0, 1});
    setOpenPorts(slaves[2], {0, 1});
    setOpenPorts(slaves[3], {0, 1});
    setOpenPorts(slaves[4], {0});

    expected_map.clear();
    for (uint16_t i = 0; i < 5; ++i)
    {
        expected_map[i] = parent_of.at(i);
    }
    auto topology = getTopology(slaves).value();
    ASSERT_EQ(expected_map, parents(topology));
    EXPECT_FALSE(anyAmbiguous(topology));
    for (uint16_t i = 1; i < 5; ++i)
    {
        EXPECT_EQ(1, topology[i].parent_port) << "slave " << i;
        EXPECT_EQ(0, topology[i].entry_port) << "slave " << i;
    }

    // Case 2 : simple branch ( 0 - 1 - 2 - 3 )
    //                              |
    //                              4
    parent_of = {0, 0, 1, 2, 1};

    setOpenPorts(slaves[0], {0, 1});
    setOpenPorts(slaves[1], {0, 1, 2});
    setOpenPorts(slaves[2], {0, 1});
    setOpenPorts(slaves[3], {0});
    setOpenPorts(slaves[4], {0});

    expected_map.clear();
    for (uint16_t i = 0; i < 5; ++i)
    {
        expected_map[i] = parent_of.at(i);
    }
    topology = getTopology(slaves).value();
    ASSERT_EQ(expected_map, parents(topology));
    EXPECT_EQ(1, topology[2].parent_port);
    EXPECT_EQ(2, topology[4].parent_port);

    // Case 3 : multiple branches ( 0 - 1 - 2 )
    //                              |   |
    //                              4   3
    parent_of = {0, 0, 1, 1, 0};

    setOpenPorts(slaves[0], {0, 1, 2});
    setOpenPorts(slaves[1], {0, 1, 2});
    setOpenPorts(slaves[2], {0});
    setOpenPorts(slaves[3], {0});
    setOpenPorts(slaves[4], {0});

    expected_map.clear();
    for (uint16_t i = 0; i < 5; ++i)
    {
        expected_map[i] = parent_of.at(i);
    }
    topology = getTopology(slaves).value();
    ASSERT_EQ(expected_map, parents(topology));
    EXPECT_EQ(2, topology[4].parent_port);

    // Case 4 : invalid topology [lone slave] ( 0 - 1 - 2 - 3    4 )
    setOpenPorts(slaves[4], {});
    auto lone = getTopology(slaves);
    ASSERT_FALSE(lone.has_value());
    ASSERT_EQ(lone.error(), TopologyError::NO_OPEN_PORT);
}

// Without DC receive times, a slave entered on port 1 cannot be told apart from other wirings producing the same
// scan: the most likely wiring is returned and the links that differ between the candidates are flagged.
// Master -> A.p0, A.p1 -> B.p1 (B reversed), B.p0 -> C.p0: scan order A, C, B.
// Same scan: Master -> B.p1, B.p0 -> A.p0, A.p1 -> C.p0.
TEST(Diagnostics, get_topology_reversed_slave_in_line_without_receive_times)
{
    std::vector<Slave> slaves(3);
    uint16_t const A = 0;
    uint16_t const C = 1;
    uint16_t const B = 2;
    slaves[0].address = A;
    slaves[1].address = C;
    slaves[2].address = B;

    setOpenPorts(slaves[0], {0, 1});
    setOpenPorts(slaves[1], {0});
    setOpenPorts(slaves[2], {0, 1});

    auto topology = getTopology(slaves).value();
    std::unordered_map<uint16_t, uint16_t> expected{{A, A}, {B, A}, {C, B}};
    ASSERT_EQ(expected, parents(topology));
    EXPECT_EQ(1, topology[B].entry_port);
    EXPECT_EQ(1, topology[B].parent_port);
    EXPECT_EQ(0, topology[C].parent_port);
    EXPECT_TRUE(topology[A].ambiguous);
    EXPECT_TRUE(topology[B].ambiguous);
    EXPECT_TRUE(topology[C].ambiguous);
}

// Master -> A.p0, A.p1 -> B.p1 (B reversed junction), B.p2 -> C.p0, B.p0 -> D.p0, B.p3 -> E.p0.
// Scan order A, C, D, B, E. Port 0 of A is the only way in, B is the only slave with four ports: unique.
TEST(Diagnostics, get_topology_reversed_junction)
{
    std::vector<Slave> slaves(5);
    uint16_t const A = 0;
    uint16_t const C = 1;
    uint16_t const D = 2;
    uint16_t const B = 3;
    uint16_t const E = 4;
    slaves[0].address = A;
    slaves[1].address = C;
    slaves[2].address = D;
    slaves[3].address = B;
    slaves[4].address = E;

    setOpenPorts(slaves[0], {0, 1});
    setOpenPorts(slaves[1], {0});
    setOpenPorts(slaves[2], {0});
    setOpenPorts(slaves[3], {0, 1, 2, 3});
    setOpenPorts(slaves[4], {0});

    auto topology = getTopology(slaves).value();
    std::unordered_map<uint16_t, uint16_t> expected{{A, A}, {B, A}, {C, B}, {D, B}, {E, B}};
    ASSERT_EQ(expected, parents(topology));
    EXPECT_EQ(1, topology[B].entry_port);
    EXPECT_EQ(2, topology[C].parent_port);
    EXPECT_EQ(0, topology[D].parent_port);
    EXPECT_EQ(3, topology[E].parent_port);
}

// Closed ring: the last slave's port 1 is wired back to the master redundancy port, not to a slave.
TEST(Diagnostics, get_topology_closed_ring)
{
    std::vector<Slave> slaves(3);
    for (uint16_t i = 0; i < 3; ++i)
    {
        slaves[i].address = i;
        setOpenPorts(slaves[i], {0, 1});
    }

    auto topology = getTopology(slaves).value();
    std::unordered_map<uint16_t, uint16_t> expected{{0, 0}, {1, 0}, {2, 1}};
    ASSERT_EQ(expected, parents(topology));
}

// Scan J, L, A, B, D without receive times: J.p3 -> L and J.p1 -> A -> B -> D. Reversing B and A (J.p3 -> B -> A -> L,
// J.p1 -> D) gives the same scan, but a slave without receive times is taken as entered through port 0 when it fits.
TEST(Diagnostics, get_topology_takes_slaves_without_receive_times_as_entered_on_port_0)
{
    std::vector<Slave> slaves(5);
    uint16_t const J = 0;
    uint16_t const L = 1;
    uint16_t const A = 2;
    uint16_t const B = 3;
    uint16_t const D = 4;
    for (uint16_t i = 0; i < 5; ++i)
    {
        slaves[i].address = i;
    }

    setOpenPorts(slaves[J], {0, 1, 3});
    setOpenPorts(slaves[L], {0});
    setOpenPorts(slaves[A], {0, 1});
    setOpenPorts(slaves[B], {0, 1});
    setOpenPorts(slaves[D], {0});

    auto topology = getTopology(slaves).value();
    std::unordered_map<uint16_t, uint16_t> expected{{J, J}, {L, J}, {A, J}, {B, A}, {D, B}};
    ASSERT_EQ(expected, parents(topology));
    EXPECT_FALSE(anyAmbiguous(topology));
}
