#include "kickcat/EmulatedNetwork.h"

#include <algorithm>

namespace kickcat
{
    namespace
    {
        // EtherCAT port forwarding/processing order.
        constexpr std::array<uint8_t, 4> PORT_ORDER{0, 3, 1, 2};

        uint8_t indexInOrder(uint8_t port)
        {
            for (uint8_t i = 0; i < 4; ++i)
            {
                if (PORT_ORDER[i] == port)
                {
                    return i;
                }
            }
            return 0;
        }

        constexpr uint8_t LOOP_CLOSED = 0x3;
        constexpr uint8_t LOST_PORT = 0xFF;

        // Writes reaching the loop settings (0x0101): the processing order is rebuilt before the next frame.
        bool writesLoopControl(DatagramHeader const* header)
        {
            switch (header->command)
            {
                case Command::NOP:
                case Command::APRD:
                case Command::FPRD:
                case Command::BRD:
                case Command::LRD:
                case Command::LWR:
                case Command::LRW:
                {
                    return false;
                }
                default:
                {
                    uint16_t const offset = static_cast<uint16_t>(header->address >> 16);
                    return (offset <= reg::ESC_DL_PORT) and ((offset + header->len) > reg::ESC_DL_PORT);
                }
            }
        }

        // Physical access reaching the system time or its control loop (0x0910:0x0935).
        bool samplesSystemTime(DatagramHeader const* header)
        {
            switch (header->command)
            {
                case Command::LRD:
                case Command::LWR:
                case Command::LRW:
                {
                    return false;
                }
                default:
                {
                    uint16_t const offset = static_cast<uint16_t>(header->address >> 16);
                    return (offset <= reg::DC_SPEED_CNT_FILTER_DEPTH) and ((offset + header->len) > reg::DC_SYSTEM_TIME);
                }
            }
        }

        // ESC datasheet sec. II 2.15.1.1: other writes to 0x0900 count the WKC without latching.
        bool latchesReceiveTimes(Command command)
        {
            return (command == Command::BWR) or (command == Command::FPWR);
        }

        // Cable propagation delay between two ESCs. Kept at zero for now: the per-ESC
        // forwarding delay alone yields ordered, non-degenerate port deltas.
        constexpr nanoseconds CABLE_DELAY = 0ns;
    }

    EmulatedNetwork::EmulatedNetwork(std::vector<EmulatedESC*> slaves)
        : slaves_(std::move(slaves))
    {
        nodes_.resize(slaves_.size());
        for (size_t i = 0; i < slaves_.size(); ++i)
        {
            nodes_[i].esc = slaves_[i];
        }
        buildLine();
    }

    void EmulatedNetwork::buildLine()
    {
        for (auto& node : nodes_)
        {
            node.ports = {};
        }
        for (size_t i = 0; i + 1 < nodes_.size(); ++i)
        {
            nodes_[i].ports[1]     = Port{i + 1, 0, false, true};
            nodes_[i + 1].ports[0] = Port{i,     1, false, true};
        }
        injection_node_  = 0;
        injection_port_  = 0;
        redundancy_node_ = NO_NODE;
        custom_topology_ = false;
        routes_stale_    = true;
    }

    void EmulatedNetwork::connect(size_t node_a, uint8_t port_a, size_t node_b, uint8_t port_b)
    {
        if (not custom_topology_)
        {
            // First explicit link drops the default daisy chain.
            for (auto& node : nodes_)
            {
                node.ports = {};
            }
            custom_topology_ = true;
        }
        nodes_[node_a].ports[port_a] = Port{node_b, port_b, false, true};
        nodes_[node_b].ports[port_b] = Port{node_a, port_a, false, true};
        routes_stale_ = true;
    }

    void EmulatedNetwork::setInjection(size_t node, uint8_t port)
    {
        injection_node_ = node;
        injection_port_ = port;
        routes_stale_ = true;
    }

    void EmulatedNetwork::setRedundancyInjection(size_t node, uint8_t port)
    {
        redundancy_node_ = node;
        redundancy_port_ = port;
        routes_stale_ = true;
    }

    void EmulatedNetwork::setLinkState(size_t node_a, size_t node_b, bool up)
    {
        if ((node_a >= nodes_.size()) or (node_b >= nodes_.size()))
        {
            return;  // no such link: ignore rather than index out of bounds
        }
        for (uint8_t p = 0; p < PORT_COUNT; ++p)
        {
            Port& port = nodes_[node_a].ports[p];
            if (port.peer_node == node_b)
            {
                setPortLink(node_b, port.peer_port, up);
                setPortLink(node_a, p, up);
            }
        }
        rebuild();
    }

    void EmulatedNetwork::setPortLink(size_t node, uint8_t port, bool up)
    {
        Port& p = nodes_[node].ports[port];
        if (p.up and (not up) and (not p.closed))
        {
            // Datasheet sec2 2.9.6: counts on an open port, stops at 0xFF.
            uint16_t const address = static_cast<uint16_t>(reg::LOST_LINK_COUNTER + port);
            uint8_t count = 0;
            nodes_[node].esc->read(address, &count, sizeof(count));
            if (count < 0xFF)
            {
                ++count;
                nodes_[node].esc->write(address, &count, sizeof(count));
            }
        }
        p.up = up;
    }

    void EmulatedNetwork::setMasterLinkState(bool redundancy, bool up)
    {
        size_t node = injection_node_;
        uint8_t port = injection_port_;
        if (redundancy)
        {
            node = redundancy_node_;
            port = redundancy_port_;
        }
        if (not isValidInjection(node, port))
        {
            return;
        }
        setPortLink(node, port, up);
        rebuild();
    }

    EmulatedNetwork::Route EmulatedNetwork::walkRoute(size_t node, uint8_t port, size_t other_node, uint8_t other_port,
                                                      size_t budget) const
    {
        Route route;
        if (not nodes_[node].ports[port].open())
        {
            route.end = RouteEnd::LOST;
            return route;
        }
        size_t exit_node = NO_NODE;
        uint8_t exit_port = 0;
        walkFrame(node, port, route.order, exit_node, exit_port, budget);
        if (exit_port == LOST_PORT)
        {
            route.end = RouteEnd::LOST;
        }
        else if ((other_node != NO_NODE) and (exit_node == other_node) and (exit_port == other_port))
        {
            route.end = RouteEnd::CROSSES;
        }
        return route;
    }

    bool EmulatedNetwork::walkFrame(size_t node, uint8_t entry_port, std::vector<Hop>& order,
                                    size_t& exit_node, uint8_t& exit_port, size_t& budget) const
    {
        if (budget == 0)
        {
            return true; // malformed cyclic wiring: stop the walk instead of recursing forever
        }
        --budget;

        if (entry_port == 0)
        {
            order.push_back({node, false});
        }

        uint8_t start = indexInOrder(entry_port);
        for (uint8_t k = 1; k < PORT_COUNT; ++k)
        {
            uint8_t p = PORT_ORDER[(start + k) % PORT_COUNT];
            Port const& port = nodes_[node].ports[p];
            if (not port.open())
            {
                if (p == 0)
                {
                    order.push_back({node, not port.closed}); // closed port 0 loops back through the EPU
                }
                continue;
            }
            if (port.to_master)
            {
                exit_node = node;
                exit_port = p;
                return true; // frame leaves the segment through the master port
            }
            if (not nodes_[port.peer_node].ports[port.peer_port].open())
            {
                exit_node = NO_NODE;
                exit_port = LOST_PORT;
                return true; // a closed port receives nothing: the frame is lost
            }
            if (walkFrame(port.peer_node, port.peer_port, order, exit_node, exit_port, budget))
            {
                return true;
            }
            if (p == 0)
            {
                order.push_back({node, false}); // frame came back into port 0: EPU passage
            }
        }
        return false; // frame leaves back through its entry port
    }

    nanoseconds EmulatedNetwork::buildReceiveTimes(size_t node, uint8_t entry_port, nanoseconds t_in,
                                                   std::vector<bool>& visited)
    {
        if (visited[node])
        {
            return t_in;
        }
        visited[node] = true;

        recv_offset_[node][entry_port] = t_in;
        recv_reached_[node][entry_port] = true;
        if (entry_port == 0)
        {
            epu_offset_[node] = t_in; // EPU sits right behind port 0 reception
        }

        nanoseconds const fwd = nodes_[node].esc->forwardingDelay();
        nanoseconds t = t_in + fwd;

        uint8_t start = indexInOrder(entry_port);
        for (uint8_t k = 1; k < PORT_COUNT; ++k)
        {
            uint8_t p = PORT_ORDER[(start + k) % PORT_COUNT];
            Port const& port = nodes_[node].ports[p];
            if (not port.open())
            {
                if (p == 0)
                {
                    epu_offset_[node] = t;   // closed port 0: loopback through the EPU
                }
                continue;
            }
            if (port.to_master or (not nodes_[port.peer_node].ports[port.peer_port].open()))
            {
                break; // frame leaves the segment or is lost: nothing downstream sees it
            }
            if (not visited[port.peer_node])
            {
                t += CABLE_DELAY;
                nanoseconds t_child_out = buildReceiveTimes(port.peer_node, port.peer_port, t, visited);
                t = t_child_out + CABLE_DELAY;
                recv_offset_[node][p] = t;   // frame received back from the child branch
                recv_reached_[node][p] = true;
                if (p == 0)
                {
                    epu_offset_[node] = t;   // EPU passage on the way back through port 0
                }
                t += fwd;
            }
        }
        return t;
    }

    void EmulatedNetwork::computeDlStatus()
    {
        for (auto& node : nodes_)
        {
            // Bit 0: PDI operational (the emulated EEPROM is loaded at once), bit 1: PDI watchdog
            // not expired (not modeled). Some masters wait for bit 0 before reading the EEPROM.
            uint16_t dl = 0x0003;
            for (uint8_t p = 0; p < PORT_COUNT; ++p)
            {
                Port const& port = node.ports[p];
                if (port.linked())
                {
                    dl |= static_cast<uint16_t>(1u << (4 + p));        // PL_portX
                    dl |= static_cast<uint16_t>(1u << (9 + 2 * p));    // COM_portX
                }
                if (not port.open())
                {
                    dl |= static_cast<uint16_t>(1u << (8 + 2 * p));    // LOOP_portX
                }
            }
            node.esc->write(reg::ESC_DL_STATUS, &dl, sizeof(dl));
        }
    }

    bool EmulatedNetwork::isValidInjection(size_t node, uint8_t port) const
    {
        // NO_NODE is size_t(-1): the node bound also rejects "no injection".
        return (node < nodes_.size()) and (port < PORT_COUNT);
    }

    void EmulatedNetwork::rebuild()
    {
        bool const has_nominal = isValidInjection(injection_node_, injection_port_);
        bool const has_redundancy = isValidInjection(redundancy_node_, redundancy_port_);

        loop_revert_at_ = nanoseconds::max();

        // Master injection points are derived here so connect() only manages wires.
        for (auto& node : nodes_)
        {
            // Auto close and open are taken as auto: neither the closed-wait state nor frames lost on an open port
            // without link are modelled.
            uint8_t loop = node.esc->loopControl();
            loop_revert_at_ = std::min(loop_revert_at_, node.esc->loopRevertTime());
            for (auto& port : node.ports)
            {
                port.to_master = false;
                port.closed    = (loop & LOOP_CLOSED) == LOOP_CLOSED;
                loop = static_cast<uint8_t>(loop >> 2);
            }
        }
        if (has_nominal)
        {
            nodes_[injection_node_].ports[injection_port_].to_master = true;
        }
        if (has_redundancy)
        {
            nodes_[redundancy_node_].ports[redundancy_port_].to_master = true;
        }

        size_t const n = nodes_.size();
        // Worst case frame walk: both directions of every port of every node, plus the
        // injection hop - anything longer means a wiring cycle.
        size_t const walk_budget = 2 * PORT_COUNT * (n + 1);

        routes_ = {};
        if (has_nominal)
        {
            routes_[0] = walkRoute(injection_node_, injection_port_, redundancy_node_, redundancy_port_, walk_budget);
        }
        if (has_redundancy)
        {
            // With the ring closed the tail frame streams through every slave without an EPU passage and exits at the
            // head: an empty order. On a break each half is processed by exactly one frame, from the break outward -
            // the partition keeps the master's summed WKC correct.
            routes_[1] = walkRoute(redundancy_node_, redundancy_port_, injection_node_, injection_port_, walk_budget);
        }

        recv_offset_.assign(n, std::array<nanoseconds, PORT_COUNT>{});
        recv_reached_.assign(n, std::array<bool, PORT_COUNT>{});
        epu_offset_.assign(n, 0ns);
        std::vector<bool> visited_time(n, false);
        if (has_nominal and nodes_[injection_node_].ports[injection_port_].open())
        {
            buildReceiveTimes(injection_node_, injection_port_, 0ns, visited_time);
        }
        if (has_redundancy and nodes_[redundancy_node_].ports[redundancy_port_].open())
        {
            buildReceiveTimes(redundancy_node_, redundancy_port_, 0ns, visited_time);
            // The redundant copy enters here even when the nominal walk already visited the node.
            recv_reached_[redundancy_node_][redundancy_port_] = true;
        }

        computeDlStatus();
        routes_stale_ = false;
    }

    void EmulatedNetwork::writeReceiveTimes(size_t node, nanoseconds base)
    {
        // Receive times latch the slave's local clock: a drifting slave latches
        // drifted timestamps, which is what the master's offset computation consumes.
        // A port no frame enters keeps its previous value.
        EmulatedESC* esc = nodes_[node].esc;
        for (uint8_t p = 0; p < PORT_COUNT; ++p)
        {
            if (not recv_reached_[node][p])
            {
                continue;
            }
            uint32_t raw = static_cast<uint32_t>(esc->localClock(base + recv_offset_[node][p]).count());
            esc->write(static_cast<uint16_t>(reg::DC_RECEIVED_TIME + p * sizeof(raw)), &raw, sizeof(raw));
        }

        uint64_t epu = static_cast<uint64_t>(esc->localClock(base + epu_offset_[node]).count());
        esc->write(reg::DC_ECAT_RECEIVED_TIME, &epu, sizeof(epu));
    }

    bool EmulatedNetwork::route(Frame& frame, bool redundancy)
    {
        // One injection instant per frame: every ESC sees it at its own offset along the walk.
        nanoseconds const base = since_ecat_epoch() + send_latency_[redundancy];

        // A temporary loop setting reverts by itself, without a write to mark the routes stale.
        if (routes_stale_ or (base >= loop_revert_at_))
        {
            rebuild();
        }

        Route const& route_taken = routes_[redundancy];

        frame.resetContext();
        bool destroyed = false;
        bool loop_written = false;
        while (true)
        {
            auto [header, data, wkc] = frame.peekDatagram();
            if (header == nullptr)
            {
                break;
            }

            uint16_t offset = static_cast<uint16_t>(header->address >> 16);
            bool latch = latchesReceiveTimes(header->command) and (offset == reg::DC_RECEIVED_TIME);
            bool const timed = samplesSystemTime(header);
            loop_written = loop_written or writesLoopControl(header);

            for (auto const& hop : route_taken.order)
            {
                if (hop.port0_lost)
                {
                    if (header->circulating)
                    {
                        // Already circulated once: this ESC destroys the frame. Cut-through
                        // forwarding means upstream hops still process every datagram.
                        destroyed = true;
                        break;
                    }
                    header->circulating = 1;
                }
                uint16_t wkc_before = *wkc;
                EmulatedESC* esc = nodes_[hop.node].esc;
                if (timed)
                {
                    esc->setProcessingTime(base + epu_offset_[hop.node]);
                }
                esc->processDatagram(header, data, wkc);
                if (timed)
                {
                    esc->setProcessingTime(nanoseconds::max());
                }
                // A WKC increment is the ESC's own address match: only addressed ESCs latch.
                if (latch and (*wkc != wkc_before))
                {
                    writeReceiveTimes(hop.node, base);
                }
            }
        }
        if (loop_written)
        {
            routes_stale_ = true; // loop changes apply once the current frame is through (datasheet sec2 2.4.1)
        }
        return not (destroyed or (route_taken.end == RouteEnd::LOST));
    }
}
