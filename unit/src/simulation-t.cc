#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <string>
#include <vector>

#include "kickcat/Bus.h"
#include "kickcat/ESC/EmulatedESC.h"
#include "kickcat/Link.h"
#include "kickcat/LoopbackSocket.h"
#include "kickcat/OS/Filesystem.h"
#include "kickcat/SocketNull.h"
#include "kickcat/protocol.h"
#include "kickcat/simulation/SimulatedSlave.h"
#include "kickcat/simulation/Topology.h"

using namespace kickcat;
using namespace kickcat::sim;
using json = nlohmann::json;

TEST(ParseTopology, empty_object_is_empty_plan)
{
    TopologyPlan plan = parseTopology(json::object(), 4);
    EXPECT_FALSE(plan.injection.has_value());
    EXPECT_TRUE(plan.links.empty());
    EXPECT_FALSE(plan.redundancy_injection.has_value());
}

TEST(ParseTopology, parses_injection_links_redundancy)
{
    json topo = {
        {"injection", {{"node", 0}, {"port", 0}}},
        {"links", json::array({
            {{"a", 0}, {"port_a", 1}, {"b", 1}, {"port_b", 0}},
            {{"a", 0}, {"port_a", 3}, {"b", 2}, {"port_b", 0}},
        })},
        {"redundancy_injection", {{"node", 2}, {"port", 1}}},
    };
    TopologyPlan plan = parseTopology(topo, 3);

    ASSERT_TRUE(plan.injection.has_value());
    EXPECT_EQ(plan.injection->node, 0);
    ASSERT_EQ(plan.links.size(), 2u);
    EXPECT_EQ(plan.links[1].a, 0);
    EXPECT_EQ(plan.links[1].port_a, 3);
    EXPECT_EQ(plan.links[1].b, 2);
    ASSERT_TRUE(plan.redundancy_injection.has_value());
    EXPECT_EQ(plan.redundancy_injection->node, 2);
}

TEST(ParseTopology, rejects_out_of_range_node)
{
    json topo = {{"links", json::array({{{"a", 0}, {"port_a", 1}, {"b", 5}, {"port_b", 0}}})}};
    EXPECT_THROW(parseTopology(topo, 3), std::runtime_error);  // node 5 >= count 3
}

TEST(ParseTopology, rejects_out_of_range_port)
{
    json topo = {{"injection", {{"node", 0}, {"port", 9}}}};
    EXPECT_THROW(parseTopology(topo, 3), std::runtime_error);  // port 9 >= PORT_COUNT
}

namespace
{
    constexpr char const* PHYSICS_CONFIG = "physics_sim_test.json";
    constexpr char const* PHYSICS_ESI    = "physics_sim_test.xml";

    // Builds a slave from the basic test ESI with its Physics attribute replaced, and returns
    // the port descriptor register (0x0007) seen by the slave.
    uint8_t portDescriptorFor(std::string const& physics)
    {
        std::vector<uint8_t> raw = filesystem::readFile("kickcat_esi_test_basic.xml").value();
        std::string esi(raw.begin(), raw.end());
        std::string const original = "Physics=\"YY\"";
        std::size_t pos = esi.find(original);
        EXPECT_NE(pos, std::string::npos);
        esi.replace(pos, original.size(), "Physics=\"" + physics + "\"");

        EXPECT_TRUE(filesystem::writeFile(PHYSICS_ESI, esi));
        EXPECT_TRUE(filesystem::writeFile(PHYSICS_CONFIG, std::string{"{\"esi\": \""} + PHYSICS_ESI + "\"}"));

        SimulatedSlave sim = buildSlave(PHYSICS_CONFIG);
        uint8_t desc = 0;
        sim.esc->read(reg::PORT_DESC, &desc, sizeof(desc));

        EXPECT_TRUE(filesystem::removeFile(PHYSICS_CONFIG));
        EXPECT_TRUE(filesystem::removeFile(PHYSICS_ESI));
        return desc;
    }
}

TEST(SimulatedSlave, port_descriptor_follows_esi_physics)
{
    EXPECT_EQ(portDescriptorFor("YY"),   0x0F);  // ports 0-1 MII
    EXPECT_EQ(portDescriptorFor("YYKK"), 0xAF);  // ports 0-1 MII, ports 2-3 EBUS
    EXPECT_EQ(portDescriptorFor("KK"),   0x0A);  // ports 0-1 EBUS
}

TEST(SimulatedSlave, reset_restores_the_startup_state)
{
    SimulatedSlave sim = buildSlave("ecat402-drive.json");
    sim.slave->start();

    auto loopback = std::make_shared<LoopbackSocket>(std::vector<EmulatedESC*>{sim.esc.get()},
                                                     [&]() { sim.slave->routine(); });
    auto link = std::make_shared<Link>(loopback, std::make_shared<SocketNull>(), [](){});
    std::vector<uint8_t> iomap(PDO_MAX_SIZE);
    auto goToSafeOp = [&](Bus& bus)
    {
        bus.init(0ms);
        bus.createMapping(iomap.data(), iomap.size());
        bus.requestState(State::SAFE_OP);
        bus.waitForState(State::SAFE_OP, 1s);
    };

    CoE::Entry* assignment   = std::get<1>(CoE::findObject(*sim.dictionary, 0x1C12, 1));
    CoE::Entry* control_word = std::get<1>(CoE::findObject(*sim.dictionary, 0x6040, 0));
    uint16_t const default_assignment = *static_cast<uint16_t*>(assignment->data);
    ASSERT_NE(0x1601, default_assignment);
    *static_cast<uint16_t*>(assignment->data) = 0x1601;

    Bus bus(link);
    goToSafeOp(bus);
    ASSERT_TRUE(control_word->is_mapped);
    *static_cast<uint16_t*>(control_word->data) = 0x000F;

    resetSlave(sim);
    EXPECT_EQ(State::INIT, sim.slave->state());
    EXPECT_EQ(default_assignment, *static_cast<uint16_t*>(assignment->data));
    EXPECT_FALSE(control_word->is_mapped);
    EXPECT_EQ(0, *static_cast<uint16_t*>(control_word->data));

    Bus next(link);
    goToSafeOp(next);
    EXPECT_EQ(State::SAFE_OP, sim.slave->state());
}
