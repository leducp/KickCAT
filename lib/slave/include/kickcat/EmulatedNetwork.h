#ifndef KICKCAT_SLAVE_EMULATED_NETWORK_H
#define KICKCAT_SLAVE_EMULATED_NETWORK_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "kickcat/ESC/EmulatedESC.h"
#include "kickcat/Frame.h"
#include "kickcat/OS/Time.h"

namespace kickcat
{
    // Physical model of an emulated EtherCAT segment: the slaves wired through
    // their ports plus the master injection point(s). It routes a frame through
    // the slaves in real physical order (EtherCAT port order 0 -> 3 -> 1 -> 2,
    // branches traversed depth-first, loopback at open or broken ports) instead of
    // blindly handing every datagram to every slave.
    //
    // The topology is static between control-plane events (build, or a wire
    // break/heal), so the processing order, DL_STATUS and DC receive-time offsets
    // are precomputed once and only recomputed when a link state changes. The
    // per-frame hot path is then a flat iteration over the precomputed order, with
    // no allocation - same cost as the historical "loop over all slaves".
    class EmulatedNetwork
    {
    public:
        static constexpr uint8_t PORT_COUNT = 4;
        static constexpr size_t  NO_NODE    = static_cast<size_t>(-1);

        // Slaves are given in nominal (head-to-tail) order and wired as a daisy
        // chain by default (slave[i].port1 <-> slave[i+1].port0, master injecting on
        // slave[0].port0) - the historical line behaviour. Call connect()/
        // setInjection()/setRedundancyInjection() to define a different topology.
        explicit EmulatedNetwork(std::vector<EmulatedESC*> slaves);

        // Topology definition. A connect() call drops the default line and lets the
        // caller wire the segment explicitly; the layout is (re)computed lazily on
        // the next route() / setLinkState().
        void connect(size_t node_a, uint8_t port_a, size_t node_b, uint8_t port_b);
        void setInjection(size_t node, uint8_t port);            // nominal master port (head)
        void setRedundancyInjection(size_t node, uint8_t port);  // tail master port; enables redundancy

        // Runtime fault injection: break or heal the wire between two slaves. Flips
        // both endpoints to loopback and triggers a one-time order/DL_STATUS rebuild.
        void setLinkState(size_t node_a, size_t node_b, bool up);

        // Break or heal the cable between a master port and the slave it is plugged in.
        void setMasterLinkState(bool redundancy, bool up);

        // Time a frame takes from the master to the wire of a master port, added to the instant it is routed: models
        // the latency of the master's send path.
        void setSendLatency(bool redundancy, nanoseconds latency) { send_latency_[redundancy] = latency; }

        // Route a received frame through the slaves in physical order. `redundancy`
        // selects the tail injection path (meaningful only when redundancy is set).
        // Returns false when the frame is lost at a closed port or an ESC destroyed it (circulating flag already set
        // at a closed port 0): the frame must not be delivered back to the master.
        bool route(Frame& frame, bool redundancy = false);

        size_t size()          const { return slaves_.size(); }
        bool   hasRedundancy() const { return redundancy_node_ != NO_NODE; }

        // ESC at a node index, or nullptr if out of range. For runtime injection
        // (clock drift/jitter) driven from the out-of-band control bus.
        EmulatedESC* esc(size_t node) { if (node >= slaves_.size()) { return nullptr; } return slaves_[node]; }

        // True when a frame injected at the head reaches the tail injection point, so
        // the ring is closed: a frame entering one master port leaves the other. When
        // a wire is broken each half loops back to the port it came from instead.
        bool   ringIntact()    const { return routes_[0].end == RouteEnd::CROSSES; }

    private:
        struct Port
        {
            size_t  peer_node = NO_NODE;   // connected slave, NO_NODE if open or to the master
            uint8_t peer_port = 0;
            bool    to_master = false;     // master injection point on this port
            bool    up        = true;      // physical link present (false == broken wire or master cable)
            bool    closed    = false;     // loop setting in force (ESC DL control 0x0101), sampled at rebuild

            bool linked() const { return (to_master or (peer_node != NO_NODE)) and up; }
            bool open()   const { return linked() and not closed; }
        };
        struct Node
        {
            EmulatedESC* esc;
            std::array<Port, PORT_COUNT> ports{};
        };

        // One EPU passage of the frame walk. A passage at a port 0 closed by a link loss is where real
        // ESCs handle the circulating flag: set it, or destroy an already-flagged frame.
        struct Hop
        {
            size_t node;
            bool   port0_lost;
        };

        // Where the frame injected at a master port leaves the network.
        enum class RouteEnd
        {
            RETURNS,    // back through the master port it entered
            CROSSES,    // through the other master port: the ring is closed
            LOST,       // at a closed port
        };
        struct Route
        {
            std::vector<Hop> order;    // EPU passages in physical processing order
            RouteEnd end = RouteEnd::RETURNS;
        };

        void buildLine();
        void rebuild();
        void setPortLink(size_t node, uint8_t port, bool up);   // counts a lost link in the ESC (0x0310)
        bool isValidInjection(size_t node, uint8_t port) const;

        // Physical frame walk from a master injection point. The EtherCAT processing unit
        // sits between port 0 and the forwarding chain, so a node processes the frame each
        // time it proceeds from port 0: entry through port 0, return from the port-0 branch,
        // or loopback at a closed port 0. Returns true when the frame left the segment
        // through a master port (recorded in exit_node/exit_port), or when the walk budget
        // is exhausted - exit_node then keeps its caller-provided value (NO_NODE after
        // rebuild()).
        Route walkRoute(size_t node, uint8_t port, size_t other_node, uint8_t other_port, size_t budget) const;
        bool walkFrame(size_t node, uint8_t entry_port, std::vector<Hop>& order,
                       size_t& exit_node, uint8_t& exit_port, size_t& budget) const;
        nanoseconds buildReceiveTimes(size_t node, uint8_t entry_port, nanoseconds t_in, std::vector<bool>& visited);
        void computeDlStatus();
        void writeReceiveTimes(size_t node, nanoseconds base);

        std::vector<EmulatedESC*> slaves_;
        std::vector<Node>         nodes_;

        size_t  injection_node_  = 0;
        uint8_t injection_port_  = 0;
        size_t  redundancy_node_ = NO_NODE;
        uint8_t redundancy_port_ = 0;

        std::array<Route, 2> routes_;            // frame injected at the nominal, redundancy master port

        // Per-(node, port) DC receive-time offset and per-node EPU offset, relative
        // to frame entry; combined with a per-latch time base when a frame latches.
        std::vector<std::array<nanoseconds, PORT_COUNT>> recv_offset_;
        std::vector<std::array<bool, PORT_COUNT>> recv_reached_;
        std::vector<nanoseconds> epu_offset_;

        nanoseconds loop_revert_at_{nanoseconds::max()};
        std::array<nanoseconds, 2> send_latency_{};

        bool custom_topology_ = false;   // true once connect() drops the default line
        bool routes_stale_ = true;      // wiring or loop settings changed: rebuild before the next frame
    };
}

#endif
