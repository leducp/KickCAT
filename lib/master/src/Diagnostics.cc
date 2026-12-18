#include "Diagnostics.h"
#include "Error.h"

#include <array>
#include <optional>
#include <utility>


namespace kickcat
{
    namespace
    {
        constexpr uint8_t PORT_ORDER[4] = {0, 3, 1, 2};
        constexpr std::size_t MAX_SOLUTIONS = 16;
        constexpr std::size_t SEARCH_BUDGET = 1000000;
        constexpr nanoseconds MAX_DELTA = nanoseconds(uint64_t(1) << 31);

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

        struct Link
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
            std::vector<Link> links;
        };

        // Enumerates the wirings that produce the scan order: each slave appears at its EPU passage, after the
        // subtrees of the branches walked before it. DC receive times prune the wirings that do not fit: a
        // branch cannot take less time than the subtree behind it.
        class TopologySearch
        {
        public:
            TopologySearch(std::vector<Slave> const& slaves, bool use_receive_times)
                : slaves_{slaves}
            {
                for (auto const& slave : slaves_)
                {
                    timed_.push_back(use_receive_times and slave.hasReceiveTimes());
                }
            }

            void run()
            {
                State state;
                state.links.resize(slaves_.size(), Link{0, 0, 0});
                explore(std::move(state), 0);
            }

            std::vector<std::vector<Link>> solutions;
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

            bool linkFits(std::vector<Link> const& links, std::size_t parent, uint8_t port, std::size_t child) const
            {
                if (not timed_[parent])
                {
                    return true;
                }

                nanoseconds span{0};
                if (timed_[child])
                {
                    span = slaves_[child].receiveSpan(links[child].entry);
                }
                else if (slaves_[child].countOpenPorts() != 1)
                {
                    return true;
                }

                Slave const& p = slaves_[parent];
                uint8_t const entry = links[parent].entry;
                nanoseconds const round_trip = p.receiveDelta(p.previousOpenPort(entry, port), port);
                if ((round_trip >= MAX_DELTA) or (span >= MAX_DELTA))
                {
                    return false; // wrapped: the later receive time is in fact the earlier one
                }
                return round_trip >= span;
            }

            bool attach(State& state, std::size_t parent, uint8_t port, std::size_t child) const
            {
                if (not linkFits(state.links, parent, port, child))
                {
                    return false;
                }
                state.links[child].parent = parent;
                state.links[child].parent_port = port;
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
                    while (true)
                    {
                        auto popped = pop(work, slave, shape);
                        if (popped)
                        {
                            options.push_back(std::move(*popped));
                        }

                        // Closing the topmost pending subtree only changes the wiring when this slave then
                        // takes it as one of its own branches.
                        auto pending = topmostPending(work.stack);
                        if (not pending)
                        {
                            break;
                        }
                        std::size_t const above = work.stack.size() - 1 - *pending;
                        std::size_t const needed = work.stack[*pending].shape.post_count;
                        if ((above < needed) or ((above - needed) >= k))
                        {
                            break;
                        }
                        if (not reduce(work, *pending, needed))
                        {
                            break;
                        }
                    }
                }
                return options;
            }

            void finish(State state)
            {
                bool ring_closed = false;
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
                            return;
                        }
                    }
                    else if ((above + 1 == needed) and (not ring_closed))
                    {
                        // Last branch wired back to the redundancy port of the master: closed ring.
                        if (not reduce(state, *pending, above))
                        {
                            return;
                        }
                        ring_closed = true;
                    }
                    else
                    {
                        return;
                    }
                }

                std::size_t master_links = state.stack.size();
                if (ring_closed)
                {
                    ++master_links;
                }
                if (master_links > 2)
                {
                    return;
                }

                for (auto const& root : state.stack)
                {
                    state.links[root.slave].parent = root.slave;
                    state.links[root.slave].parent_port = 0;
                }
                solutions.push_back(std::move(state.links));
            }

            void explore(State state, std::size_t next)
            {
                while (true)
                {
                    if ((budget_ == 0) or (solutions.size() >= MAX_SOLUTIONS))
                    {
                        truncated = true;
                        return;
                    }
                    --budget_;

                    if (next == slaves_.size())
                    {
                        finish(std::move(state));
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
            std::vector<bool> timed_;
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

        std::optional<TopologySearch> attempt;
        attempt.emplace(slaves, true);
        attempt->run();
        if (attempt->solutions.empty() and (not attempt->truncated))
        {
            // Receive times that fit no wiring cannot be trusted (e.g. a closed ring: the frame never returns
            // through the port wired to the master): rebuild from the scan and the port states only.
            attempt.emplace(slaves, false);
            attempt->run();
        }
        TopologySearch const& search = *attempt;
        if (search.solutions.empty())
        {
            if (search.truncated)
            {
                THROW_ERROR("Topology search exhausted before finding a wiring that matches the scan");
            }
            THROW_ERROR("No wiring matches the scan order and the port states");
        }

        auto const& chosen = search.solutions.front();
        for (std::size_t i = 0; i < slaves.size(); ++i)
        {
            bool ambiguous = search.truncated;
            for (auto const& other : search.solutions)
            {
                if ((other[i].parent != chosen[i].parent) or
                    (other[i].parent_port != chosen[i].parent_port) or
                    (other[i].entry != chosen[i].entry))
                {
                    ambiguous = true;
                }
            }

            TopologyLink link;
            link.parent = slaves[chosen[i].parent].address;
            link.parent_port = chosen[i].parent_port;
            link.entry_port = chosen[i].entry;
            link.ambiguous = ambiguous;
            topology[slaves[i].address] = link;
        }
        return topology;
    }
}
