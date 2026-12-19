#include "Diagnostics.h"
#include "Error.h"

#include <algorithm>
#include <array>
#include <optional>
#include <utility>


namespace kickcat
{
    namespace
    {
        constexpr uint8_t PORT_ORDER[4] = {0, 3, 1, 2};
        constexpr std::size_t SEARCH_BUDGET = 50000;
        constexpr nanoseconds MAX_DELTA = nanoseconds(uint64_t(1) << 31);
        constexpr std::size_t NO_CHILD = static_cast<std::size_t>(-1);

        // ESC datasheet sec. II 2.1.7, port descriptor: 00 is a port not implemented.
        bool isImplemented(Slave const& slave, uint8_t port)
        {
            if (port >= 4)
            {
                return false;
            }
            return ((slave.esc.ports >> (2 * port)) & 0x3) != 0;
        }

        uint8_t orderIndex(uint8_t port)
        {
            uint8_t index = 0;
            for (uint8_t i = 0; i < 4; ++i)
            {
                if (PORT_ORDER[i] == port)
                {
                    index = i;
                }
            }
            return index;
        }

        // Frame path through a slave for a given entry port: the branches walked before its EPU passage, then after.
        struct Shape
        {
            uint8_t entry{0};
            std::array<uint8_t, 3> pre{};
            uint8_t pre_count{0};
            std::array<uint8_t, 3> post{};
            uint8_t post_count{0};
        };

        Shape makeShape(uint8_t open, uint8_t entry)
        {
            Shape shape;
            shape.entry = entry;

            // The EPU sits behind port 0: entered on port 0 it processes the frame first, otherwise when the
            // frame comes back to (or loops back at) port 0.
            bool processed = (entry == 0);
            uint8_t const start = orderIndex(entry);
            for (uint8_t k = 1; k < 4; ++k)
            {
                uint8_t const port = PORT_ORDER[(start + k) % 4];
                bool const is_open = open & (1 << port);
                if (port == 0)
                {
                    if (is_open)
                    {
                        shape.pre[shape.pre_count++] = port;
                    }
                    processed = true;
                    continue;
                }
                if (not is_open)
                {
                    continue;
                }
                if (processed)
                {
                    shape.post[shape.post_count++] = port;
                }
                else
                {
                    shape.pre[shape.pre_count++] = port;
                }
            }
            return shape;
        }

        struct Attachment
        {
            std::size_t parent;
            uint8_t parent_port;
            uint8_t entry;
        };

        // A subtree under construction: complete once every branch after the EPU passage is attached.
        struct Item
        {
            std::size_t slave;
            Shape shape;
            bool complete;
        };

        struct State
        {
            std::vector<Item> stack;
            std::vector<Attachment> links;
            std::vector<std::size_t> first_child;
        };

        // Enumerates the wirings that produce the scan order: each slave appears at its EPU passage, after the
        // subtrees of the branches walked before it. DC receive times prune the wirings that do not fit: a
        // branch cannot take less time than the subtree behind it.
        class TopologySearch
        {
        public:
            TopologySearch(std::vector<Slave> const& slaves, bool use_receive_times, bool port0_upstream)
                : slaves_{slaves}
                , port0_upstream_{port0_upstream}
            {
                for (auto const& slave : slaves_)
                {
                    timed_.push_back(use_receive_times and slave.hasReceiveTimes());
                }

                untimed_junction_from_.resize(slaves_.size() + 1, false);
                for (std::size_t i = slaves_.size(); i > 0; --i)
                {
                    bool const junction = (not timed_[i - 1]) and (slaves_[i - 1].countOpenPorts() > 2);
                    untimed_junction_from_[i - 1] = junction or untimed_junction_from_[i];
                }
            }

            void run()
            {
                State state;
                state.links.resize(slaves_.size(), Attachment{0, 0, 0});
                state.first_child.resize(slaves_.size(), NO_CHILD);
                ambiguous.assign(slaves_.size(), false);
                explore(std::move(state), 0);
            }

            std::optional<std::vector<Attachment>> solution;
            std::optional<std::pair<std::size_t, uint8_t>> ring_closure;  // slave and port of the chosen wiring wired back to the master
            std::vector<bool> ambiguous;
            bool truncated{false};

        private:
            std::vector<uint8_t> entryCandidates(std::size_t i) const
            {
                Slave const& slave = slaves_[i];
                uint8_t const open = slave.openPorts();
                if (open == 0)
                {
                    THROW_ERROR("No open port on a slave - it should not exist in the bus");
                }
                if (timed_[i])
                {
                    return {slave.earliestPort()};
                }
                if (port0_upstream_ and (open & 1))
                {
                    return {0};
                }

                std::vector<uint8_t> candidates;
                for (uint8_t port : PORT_ORDER)
                {
                    if (open & (1 << port))
                    {
                        candidates.push_back(port);
                    }
                }
                return candidates;
            }

            // Lower bound of the time the frame spends behind `child`: slaves without receive times on a single path
            // forward like a wire, so the span of the first timed slave behind them still bounds the branch.
            std::optional<nanoseconds> spanBehind(State const& state, std::size_t child) const
            {
                std::size_t node = child;
                while (not timed_[node])
                {
                    int const open = slaves_[node].countOpenPorts();
                    if (open == 1)
                    {
                        return 0ns;
                    }
                    if ((open != 2) or (state.first_child[node] == NO_CHILD))
                    {
                        return std::nullopt;
                    }
                    node = state.first_child[node];
                }
                return slaves_[node].receiveSpan(state.links[node].entry);
            }

            bool linkFits(State const& state, std::size_t parent, uint8_t port, std::size_t child) const
            {
                if (not timed_[parent])
                {
                    return true;
                }

                std::optional<nanoseconds> const behind = spanBehind(state, child);
                if (not behind)
                {
                    return true;
                }
                nanoseconds const span = *behind;

                Slave const& p = slaves_[parent];
                uint8_t const entry = state.links[parent].entry;
                nanoseconds const round_trip = p.receiveDelta(p.previousOpenPort(entry, port), port);
                if ((round_trip >= MAX_DELTA) or (span >= MAX_DELTA))
                {
                    return false; // wrapped: the later receive time is in fact the earlier one
                }
                return round_trip >= span;
            }

            bool attach(State& state, std::size_t parent, uint8_t port, std::size_t child) const
            {
                if (not linkFits(state, parent, port, child))
                {
                    return false;
                }
                state.links[child].parent = parent;
                state.links[child].parent_port = port;
                if (state.first_child[parent] == NO_CHILD)
                {
                    state.first_child[parent] = child;
                }
                return true;
            }

            std::optional<std::size_t> topmostPending(std::vector<Item> const& stack) const
            {
                for (std::size_t i = stack.size(); i > 0; --i)
                {
                    if (not stack[i - 1].complete)
                    {
                        return i - 1;
                    }
                }
                return std::nullopt;
            }

            // Attach the first `count` items above the pending item at `index` to its branches after the EPU.
            bool reduce(State& state, std::size_t index, std::size_t count) const
            {
                Item& item = state.stack[index];
                for (std::size_t i = 0; i < count; ++i)
                {
                    if (not attach(state, item.slave, item.shape.post[i], state.stack[index + 1 + i].slave))
                    {
                        return false;
                    }
                }
                auto const first = state.stack.begin() + static_cast<std::ptrdiff_t>(index + 1);
                state.stack.erase(first, first + static_cast<std::ptrdiff_t>(count));
                state.stack[index].complete = true;
                return true;
            }

            // The subtree right above a pending slave becomes its first branch, or a later slave takes it and then
            // stands in its place with a subtree that contains it: either way, a first branch too short for it
            // never fits. Only a later junction without receive times escapes the bound.
            bool viable(State const& state, std::size_t next) const
            {
                if (untimed_junction_from_[next])
                {
                    return true;
                }
                for (std::size_t i = 0; i + 1 < state.stack.size(); ++i)
                {
                    Item const& item = state.stack[i];
                    Item const& above = state.stack[i + 1];
                    if (not item.complete)
                    {
                        if (not linkFits(state, item.slave, item.shape.post[0], above.slave))
                        {
                            return false;
                        }
                    }
                }
                return true;
            }

            std::optional<State> pop(State const& work, std::size_t slave, Shape const& shape) const
            {
                std::size_t const k = shape.pre_count;
                if (work.stack.size() < k)
                {
                    return std::nullopt;
                }

                State next = work;
                std::size_t const base = next.stack.size() - k;
                for (std::size_t i = 0; i < k; ++i)
                {
                    Item const& child = next.stack[base + i];
                    if (not child.complete)
                    {
                        return std::nullopt;
                    }
                    if (not attach(next, slave, shape.pre[i], child.slave))
                    {
                        return std::nullopt;
                    }
                }
                next.stack.resize(base);
                next.stack.push_back(Item{slave, shape, shape.post_count == 0});
                return next;
            }

            std::vector<State> shift(State const& state, std::size_t slave) const
            {
                std::vector<State> options;
                for (uint8_t entry : entryCandidates(slave))
                {
                    Shape const shape = makeShape(slaves_[slave].openPorts(), entry);
                    std::size_t const k = shape.pre_count;

                    State work = state;
                    work.links[slave].entry = entry;
                    bool emit = true;
                    while (true)
                    {
                        if (emit)
                        {
                            auto popped = pop(work, slave, shape);
                            if (popped and viable(*popped, slave + 1))
                            {
                                options.push_back(std::move(*popped));
                            }
                        }

                        // Closing the topmost pending subtree yields a new wiring only when this slave then takes it
                        // as one of its own branches; otherwise it may still be needed to close a deeper one.
                        auto pending = topmostPending(work.stack);
                        if (not pending)
                        {
                            break;
                        }
                        std::size_t const above = work.stack.size() - 1 - *pending;
                        std::size_t const needed = work.stack[*pending].shape.post_count;
                        if (above < needed)
                        {
                            break;
                        }
                        emit = (above - needed) < k;
                        if (not reduce(work, *pending, needed))
                        {
                            break;
                        }
                    }
                }
                return options;
            }

            struct Wiring
            {
                std::vector<Attachment> links;
                std::optional<std::pair<std::size_t, uint8_t>> ring_closure;
            };

            std::optional<Wiring> finish(State state) const
            {
                bool ring_closed = false;
                std::optional<std::pair<std::size_t, uint8_t>> closure;
                while (true)
                {
                    auto pending = topmostPending(state.stack);
                    if (not pending)
                    {
                        break;
                    }
                    std::size_t const above = state.stack.size() - 1 - *pending;
                    std::size_t const needed = state.stack[*pending].shape.post_count;
                    if (above >= needed)
                    {
                        if (not reduce(state, *pending, needed))
                        {
                            return std::nullopt;
                        }
                    }
                    else if ((above + 1 == needed) and (not ring_closed))
                    {
                        // Last branch wired back to the redundancy port of the master: closed ring.
                        Item const& closing = state.stack[*pending];
                        closure = std::make_pair(closing.slave, closing.shape.post[needed - 1]);
                        if (not reduce(state, *pending, above))
                        {
                            return std::nullopt;
                        }
                        ring_closed = true;
                    }
                    else
                    {
                        return std::nullopt;
                    }
                }

                std::size_t master_links = state.stack.size();
                if (ring_closed)
                {
                    ++master_links;
                }
                if (master_links > 2)
                {
                    return std::nullopt;
                }

                for (auto const& root : state.stack)
                {
                    state.links[root.slave].parent = root.slave;
                    state.links[root.slave].parent_port = 0;
                }
                return Wiring{std::move(state.links), closure};
            }

            // The first wiring found is kept; every other one flags the slaves it places differently.
            void record(Wiring wiring)
            {
                std::vector<Attachment> const& links = wiring.links;
                if (not solution)
                {
                    solution = std::move(wiring.links);
                    ring_closure = wiring.ring_closure;
                    return;
                }
                for (std::size_t i = 0; i < slaves_.size(); ++i)
                {
                    Attachment const& a = (*solution)[i];
                    Attachment const& b = links[i];
                    if ((a.parent != b.parent) or (a.parent_port != b.parent_port) or (a.entry != b.entry))
                    {
                        ambiguous[i] = true;
                    }
                }
            }

            void explore(State state, std::size_t next)
            {
                while (true)
                {
                    if (budget_ == 0)
                    {
                        truncated = true;
                        return;
                    }
                    --budget_;

                    if (next == slaves_.size())
                    {
                        std::optional<Wiring> wiring = finish(std::move(state));
                        if (wiring)
                        {
                            record(std::move(*wiring));
                        }
                        return;
                    }

                    std::vector<State> options = shift(state, next);
                    ++next;
                    if (options.size() == 1)
                    {
                        state = std::move(options[0]);
                        continue;
                    }
                    for (auto& option : options)
                    {
                        explore(std::move(option), next);
                    }
                    return;
                }
            }

            std::vector<Slave> const& slaves_;
            bool port0_upstream_;
            std::vector<bool> timed_;
            std::vector<bool> untimed_junction_from_;
            std::size_t budget_{SEARCH_BUDGET};
        };
    }


    std::unordered_map<uint16_t, TopologyLink> getTopology(std::vector<Slave> const& slaves)
    {
        std::unordered_map<uint16_t, TopologyLink> topology;
        if (slaves.empty())
        {
            return topology;
        }

        // A slave without receive times is assumed entered through port 0 when it is open, the normal wiring,
        // unless no wiring fits. Receive times that fit no wiring cannot be trusted (e.g. a closed ring: the frame
        // never returns through the port wired to the master): then rebuild from the scan and the port states only.
        std::optional<TopologySearch> attempt;
        bool timed = false;
        for (bool use_receive_times : {true, false})
        {
            for (bool port0_upstream : {true, false})
            {
                if (attempt and attempt->solution)
                {
                    break;
                }
                attempt.emplace(slaves, use_receive_times, port0_upstream);
                attempt->run();
                timed = use_receive_times;
            }
        }
        TopologySearch const& search = *attempt;
        if (not search.solution)
        {
            if (search.truncated)
            {
                THROW_ERROR("Topology search exhausted before finding a wiring that matches the scan");
            }
            THROW_ERROR("No wiring matches the scan order and the port states");
        }

        std::vector<Attachment> const& chosen = *search.solution;
        for (std::size_t i = 0; i < slaves.size(); ++i)
        {
            TopologyLink link;
            link.parent = slaves[chosen[i].parent].address;
            link.parent_port = chosen[i].parent_port;
            link.entry_port = chosen[i].entry;
            link.ambiguous = search.ambiguous[i] or search.truncated;

            // Receive times were set aside: a slave they place on another entry port is not proven. On a closed
            // ring the port wired back to the master latches the other copy, so it is no evidence.
            if ((not timed) and slaves[i].hasReceiveTimes())
            {
                uint8_t const earliest = slaves[i].earliestPort();
                bool const closure_port = search.ring_closure and (search.ring_closure->first == i)
                                          and (search.ring_closure->second == earliest);
                if ((earliest != link.entry_port) and (not closure_port))
                {
                    link.ambiguous = true;
                }
            }
            topology[slaves[i].address] = link;
        }
        return topology;
    }


    uint16_t countEverySlave(Slave const&)
    {
        return 1;
    }


    uint16_t countDCSlaves(Slave const& slave)
    {
        if (slave.isDCSupport())
        {
            return 1;
        }
        return 0;
    }


    RingCutLocator::RingCutLocator(std::vector<Slave> const& slaves,
                                   std::unordered_map<uint16_t, TopologyLink> const& ring_topology,
                                   SlavePort head, SlavePort tail, WkcIncrement const& wkc_increment)
    {
        constexpr std::size_t UNSET = static_cast<std::size_t>(-1);
        constexpr std::size_t WALKING = UNSET - 1;

        std::size_t const count = slaves.size();

        std::unordered_map<uint16_t, std::size_t> index;
        index.reserve(count);
        for (std::size_t i = 0; i < count; ++i)
        {
            index[slaves[i].address] = i;
        }
        auto const head_it = index.find(head.address);
        auto const tail_it = index.find(tail.address);
        if ((head_it == index.end()) or (tail_it == index.end()))
        {
            return;
        }
        std::size_t const head_index = head_it->second;
        std::size_t const tail_index = tail_it->second;
        if ((not isImplemented(slaves[head_index], head.port)) or (not isImplemented(slaves[tail_index], tail.port)))
        {
            return;
        }

        std::vector<std::size_t> parent(count);
        std::vector<uint8_t> parent_port(count);
        std::vector<uint8_t> entry_port(count);
        for (std::size_t i = 0; i < count; ++i)
        {
            auto const link = ring_topology.find(slaves[i].address);
            if ((link == ring_topology.end()) or link->second.ambiguous or (not slaves[i].hasReceiveTimes()))
            {
                return;
            }
            auto const up = index.find(link->second.parent);
            if (up == index.end())
            {
                return;
            }
            parent[i] = up->second;
            parent_port[i] = link->second.parent_port;
            entry_port[i] = link->second.entry_port;

            bool const is_root = (parent[i] == i);
            if (is_root != (i == head_index))
            {
                return;
            }
            if ((not is_root) and (parent[i] == tail_index) and (parent_port[i] == tail.port))
            {
                return;
            }
        }
        if ((entry_port[head_index] != head.port) or (entry_port[tail_index] == tail.port))
        {
            return;
        }

        // Ring path, collected from the tail; position[] then counts from the head.
        std::vector<std::size_t> ring;
        std::vector<std::size_t> position(count, UNSET);
        std::size_t node = tail_index;
        while (true)
        {
            if (position[node] != UNSET)
            {
                return;
            }
            position[node] = ring.size();
            ring.push_back(node);
            if (node == head_index)
            {
                break;
            }
            node = parent[node];
        }
        std::reverse(ring.begin(), ring.end());
        for (std::size_t k = 0; k < ring.size(); ++k)
        {
            position[ring[k]] = k;
        }

        // A cut of the ring path takes every branch of the ring slaves behind it to the redundancy side.
        std::vector<uint32_t> weight(ring.size(), 0);
        std::vector<std::size_t> branch;
        uint32_t total = 0;
        for (std::size_t i = 0; i < count; ++i)
        {
            node = i;
            while (position[node] == UNSET)
            {
                position[node] = WALKING;
                branch.push_back(node);
                node = parent[node];
            }
            if (position[node] == WALKING)
            {
                return;
            }
            for (std::size_t walked : branch)
            {
                position[walked] = position[node];
            }
            branch.clear();

            uint16_t const increment = wkc_increment(slaves[i]);
            weight[position[i]] += increment;
            total += increment;
        }

        // Counts beyond the 16 bit working counter wrap: they cannot tell the cuts apart.
        if (total > UINT16_MAX)
        {
            return;
        }

        uint32_t nominal = 0;
        for (std::size_t cut = 0; cut <= ring.size(); ++cut)
        {
            if (cut > 0)
            {
                nominal += weight[cut - 1];
            }

            RingCut found;
            if (cut > 0)
            {
                uint8_t port = tail.port;
                if (cut < ring.size())
                {
                    port = parent_port[ring[cut]];
                }
                found.nominal_side = SlavePort{slaves[ring[cut - 1]].address, port};
            }
            if (cut < ring.size())
            {
                found.redundancy_side = SlavePort{slaves[ring[cut]].address, entry_port[ring[cut]]};
            }
            cuts_.push_back(found);
            nominal_.push_back(nominal);
        }
        total_ = total;
    }


    bool RingCutLocator::usable() const
    {
        return not cuts_.empty();
    }


    RingCutLocator::Candidates RingCutLocator::locate(uint16_t reached_from_nominal,
                                                      uint16_t reached_from_redundancy) const
    {
        if (static_cast<uint16_t>(total_ - reached_from_nominal) != reached_from_redundancy)
        {
            return {cuts_.end(), cuts_.end()};
        }
        auto const [low, high] = std::equal_range(nominal_.begin(), nominal_.end(), uint32_t{reached_from_nominal});
        return {cuts_.begin() + (low - nominal_.begin()), cuts_.begin() + (high - nominal_.begin())};
    }


    std::vector<RingCut> locateRingCut(std::vector<Slave> const& slaves,
                                       std::unordered_map<uint16_t, TopologyLink> const& ring_topology,
                                       SlavePort head, SlavePort tail,
                                       uint16_t reached_from_nominal, uint16_t reached_from_redundancy,
                                       WkcIncrement const& wkc_increment)
    {
        RingCutLocator const locator(slaves, ring_topology, head, tail, wkc_increment);
        auto const [first, last] = locator.locate(reached_from_nominal, reached_from_redundancy);
        return std::vector<RingCut>(first, last);
    }
}
