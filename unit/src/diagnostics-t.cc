#include "kickcat/Diagnostics.h"
#include "kickcat/Error.h"
#include <gtest/gtest.h>
#include <array>
#include <cstring>
#include <tuple>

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
    auto topology = getTopology(slaves);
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
    topology = getTopology(slaves);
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
    topology = getTopology(slaves);
    ASSERT_EQ(expected_map, parents(topology));
    EXPECT_EQ(2, topology[4].parent_port);

    // Case 4 : invalid topology [lone slave] ( 0 - 1 - 2 - 3    4 )
    setOpenPorts(slaves[4], {});
    ASSERT_THROW(getTopology(slaves), Error);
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

    auto topology = getTopology(slaves);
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

    auto topology = getTopology(slaves);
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

    auto topology = getTopology(slaves);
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

    auto topology = getTopology(slaves);
    std::unordered_map<uint16_t, uint16_t> expected{{J, J}, {L, J}, {A, J}, {B, A}, {D, B}};
    ASSERT_EQ(expected, parents(topology));
    EXPECT_FALSE(anyAmbiguous(topology));
}


namespace
{
    // A DC slave whose open ports latched distinct receive times; the values themselves are not checked.
    void giveReceiveTimes(Slave& slave)
    {
        slave.esc.features = ESC::feature::DC_AVAILABLE;
        slave.esc.ports = 0xFF;
        for (uint8_t port = 0; port < 4; ++port)
        {
            slave.dc_received_time[port] = nanoseconds(100 * (port + 1));
        }
    }

    // {nominal side address, port, redundancy side address, port}, -1 for a cable from the master
    using CutSides = std::array<int, 4>;

    std::vector<CutSides> sides(std::vector<RingCut> const& cuts)
    {
        std::vector<CutSides> result;
        for (auto const& cut : cuts)
        {
            CutSides entry{-1, -1, -1, -1};
            if (cut.nominal_side)
            {
                entry[0] = cut.nominal_side->address;
                entry[1] = cut.nominal_side->port;
            }
            if (cut.redundancy_side)
            {
                entry[2] = cut.redundancy_side->address;
                entry[3] = cut.redundancy_side->port;
            }
            result.push_back(entry);
        }
        return result;
    }

    // Ring H - J1 - J2 - T opened at the tail: T's port 1, wired to the redundancy NIC, is looped. J1.p3 -> B1 -> B2, ring on J1.p1.
    // J2.p3 -> L, J2.p1 -> X entered on its port 1, X.p0 -> Y, ring on J2.p2. Scan H, J1, B1, B2, J2, L, Y, X, T.
    // Every slave on the ring path carries a different number of slaves: [H] 1, [J1 B1 B2] 3, [J2 L Y X] 4, [T] 1.
    class RingWithJunctions : public testing::Test
    {
    protected:
        static constexpr uint16_t H = 0;
        static constexpr uint16_t J1 = 1;
        static constexpr uint16_t B1 = 2;
        static constexpr uint16_t B2 = 3;
        static constexpr uint16_t J2 = 4;
        static constexpr uint16_t L = 5;
        static constexpr uint16_t Y = 6;
        static constexpr uint16_t X = 7;
        static constexpr uint16_t T = 8;

        void SetUp() override
        {
            slaves.resize(9);
            for (uint16_t i = 0; i < 9; ++i)
            {
                slaves[i].address = i;
                giveReceiveTimes(slaves[i]);
            }
            setOpenPorts(slaves[H], {0, 1});
            setOpenPorts(slaves[J1], {0, 1, 3});
            setOpenPorts(slaves[B1], {0, 1});
            setOpenPorts(slaves[B2], {0});
            setOpenPorts(slaves[J2], {0, 1, 2, 3});
            setOpenPorts(slaves[L], {0});
            setOpenPorts(slaves[Y], {0});
            setOpenPorts(slaves[X], {0, 1});
            setOpenPorts(slaves[T], {0});

            topology[H]  = TopologyLink{H,  0, 0, false};
            topology[J1] = TopologyLink{H,  1, 0, false};
            topology[B1] = TopologyLink{J1, 3, 0, false};
            topology[B2] = TopologyLink{B1, 1, 0, false};
            topology[J2] = TopologyLink{J1, 1, 0, false};
            topology[L]  = TopologyLink{J2, 3, 0, false};
            topology[X]  = TopologyLink{J2, 1, 1, false};
            topology[Y]  = TopologyLink{X,  0, 0, false};
            topology[T]  = TopologyLink{J2, 2, 0, false};
        }

        std::vector<RingCut> locate(uint16_t nominal, uint16_t redundancy, WkcIncrement const& increment)
        {
            return locateRingCut(slaves, topology, SlavePort{H, 0}, SlavePort{T, 1}, nominal, redundancy, increment);
        }

        std::vector<Slave> slaves;
        std::unordered_map<uint16_t, TopologyLink> topology;
    };
}

// Plain ring 0 - 1 - 2 - 3 opened at the tail, slave 3's port 1 wired to the redundancy NIC: each cut, master cables included, leaves
// a different number of slaves on each side.
TEST(Diagnostics, locate_ring_cut_on_a_plain_ring)
{
    std::vector<Slave> slaves(4);
    for (uint16_t i = 0; i < 4; ++i)
    {
        slaves[i].address = i;
        setOpenPorts(slaves[i], {0, 1});
    }
    setOpenPorts(slaves[3], {0});
    auto topology = getTopology(slaves);
    for (auto& slave : slaves)
    {
        giveReceiveTimes(slave);
    }

    for (int cut = 0; cut <= 4; ++cut)
    {
        CutSides expected{cut - 1, 1, cut, 0};
        if (cut == 0)
        {
            expected[1] = -1;
        }
        if (cut == 4)
        {
            expected[2] = -1;
            expected[3] = -1;
        }
        uint16_t const nominal = static_cast<uint16_t>(cut);
        uint16_t const redundancy = static_cast<uint16_t>(4 - cut);
        auto cuts = locateRingCut(slaves, topology, SlavePort{0, 0}, SlavePort{3, 1}, nominal, redundancy, countEverySlave);
        EXPECT_EQ(std::vector<CutSides>{expected}, sides(cuts)) << "cut " << cut;
    }
}

TEST_F(RingWithJunctions, locate_ring_cut_moves_whole_branches)
{
    std::vector<std::pair<uint16_t, uint16_t>> const counts{{0, 9}, {1, 8}, {4, 5}, {8, 1}, {9, 0}};
    std::vector<CutSides> const expected
    {
        {-1, -1, H, 0},
        {H, 1, J1, 0},
        {J1, 1, J2, 0},
        {J2, 2, T, 0},
        {T, 1, -1, -1},
    };
    for (std::size_t i = 0; i < counts.size(); ++i)
    {
        auto cuts = locate(counts[i].first, counts[i].second, countEverySlave);
        EXPECT_EQ(std::vector<CutSides>{expected[i]}, sides(cuts)) << "cut " << i;
    }
}

// J1 and its branch have no DC: the DC FRMW counts the same on both sides of J1, so both cuts fit.
// J1 and its branch add nothing to the counter: the cuts on both sides of J1 count the same, so both fit.
TEST_F(RingWithJunctions, locate_ring_cut_returns_every_cut_a_counting_rule_cannot_tell_apart)
{
    auto skipJ1Branch = [&](Slave const& slave)
    {
        if ((slave.address == J1) or (slave.address == B1) or (slave.address == B2))
        {
            return uint16_t{0};
        }
        return uint16_t{1};
    };

    auto cuts = locate(1, 5, skipJ1Branch);
    std::vector<CutSides> const expected{{H, 1, J1, 0}, {J1, 1, J2, 0}};
    EXPECT_EQ(expected, sides(cuts));

    cuts = locate(1, 8, countEverySlave);
    EXPECT_EQ(std::vector<CutSides>{expected[0]}, sides(cuts));
}

// A wrong wiring would name a cable that does not exist: only a topology every link of which is certain is used.
TEST_F(RingWithJunctions, ring_cut_locator_refuses_an_uncertain_topology)
{
    auto usable = [&]()
    {
        return RingCutLocator(slaves, topology, SlavePort{H, 0}, SlavePort{T, 1}, countEverySlave).usable();
    };
    ASSERT_TRUE(usable());

    topology[Y].ambiguous = true;
    EXPECT_FALSE(usable());
    topology[Y].ambiguous = false;

    slaves[X].dc_received_time[1] = slaves[X].dc_received_time[0];     // never latched
    EXPECT_FALSE(usable());
    giveReceiveTimes(slaves[X]);

    slaves[B1].esc.features = 0;                                        // 2 ports without DC: no receive times
    EXPECT_FALSE(usable());
}

// Counts summing to less than the ring: something besides a single ring link is gone.
TEST_F(RingWithJunctions, locate_ring_cut_finds_nothing_when_slaves_are_lost)
{
    EXPECT_TRUE(locate(4, 4, countEverySlave).empty());    // a branch slave of J2 lost
    EXPECT_TRUE(locate(1, 1, countEverySlave).empty());    // ring cut twice
    EXPECT_TRUE(locate(0, 0, countEverySlave).empty());
    EXPECT_TRUE(locate(9, 9, countEverySlave).empty());
}

TEST_F(RingWithJunctions, locate_ring_cut_needs_ends_that_fit_the_topology)
{
    auto locateFrom = [&](SlavePort head, SlavePort tail)
    {
        return locateRingCut(slaves, topology, head, tail, 1, 8, countEverySlave);
    };
    ASSERT_EQ(1u, locateFrom(SlavePort{H, 0}, SlavePort{T, 1}).size());

    EXPECT_TRUE(locateFrom(SlavePort{J1, 0}, SlavePort{T, 1}).empty());     // head not linked to the master
    EXPECT_TRUE(locateFrom(SlavePort{H, 1}, SlavePort{T, 1}).empty());      // head port leads to J1
    EXPECT_TRUE(locateFrom(SlavePort{H, 0}, SlavePort{J2, 2}).empty());     // tail port leads to T
    EXPECT_TRUE(locateFrom(SlavePort{H, 0}, SlavePort{T, 0}).empty());      // tail port leads to J2
    EXPECT_TRUE(locateFrom(SlavePort{H, 0}, SlavePort{42, 1}).empty());     // no such slave
    EXPECT_TRUE(locateFrom(SlavePort{H, 0}, SlavePort{T, 4}).empty());      // no such port
    slaves[T].esc.ports = 0xF3;                                             // port 1 not implemented
    EXPECT_TRUE(locateFrom(SlavePort{H, 0}, SlavePort{T, 1}).empty());
    slaves[T].esc.ports = 0xFF;

    // Two segments, each linked to a master port: measured on a ring that was already broken.
    topology[T] = TopologyLink{T, 0, 0, false};
    EXPECT_TRUE(locateFrom(SlavePort{H, 0}, SlavePort{T, 1}).empty());

    // A slave missing from the topology.
    topology[T] = TopologyLink{J2, 2, 0, false};
    topology.erase(L);
    EXPECT_TRUE(locateFrom(SlavePort{H, 0}, SlavePort{T, 1}).empty());
}

// Built once from the measured topology, then queried on each break without allocating.
TEST_F(RingWithJunctions, ring_cut_locator_is_built_once_and_queried_on_each_break)
{
    RingCutLocator const locator(slaves, topology, SlavePort{H, 0}, SlavePort{T, 1}, countEverySlave);
    ASSERT_TRUE(locator.usable());

    auto [first, last] = locator.locate(4, 5);
    EXPECT_EQ(std::vector<CutSides>{CutSides({J1, 1, J2, 0})}, sides(std::vector<RingCut>(first, last)));

    std::tie(first, last) = locator.locate(4, 4);
    EXPECT_EQ(first, last);

    EXPECT_FALSE(RingCutLocator{}.usable());
    EXPECT_FALSE(RingCutLocator(slaves, topology, SlavePort{J1, 0}, SlavePort{T, 1}, countEverySlave).usable());
}
