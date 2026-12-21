#include "Diagnostics.h"

#include <array>
#include <optional>
#include <string>
#include <utility>


namespace kickcat
{
    namespace
    {
        class TopologyErrorCategory : public std::error_category
        {
        public:
            char const* name() const noexcept override
            {
                return "kickcat.topology";
            }

            std::string message(int ev) const override
            {
                return toString(static_cast<TopologyError>(ev));
            }
        };

        constexpr std::size_t SEARCH_BUDGET = 50000;
        constexpr nanoseconds MAX_DELTA = nanoseconds(uint64_t(1) << 31);
        constexpr std::size_t NO_CHILD = static_cast<std::size_t>(-1);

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
            uint8_t const start = portOrderIndex(entry);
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
                : timed{use_receive_times}
                , slaves_{slaves}
                , port0_upstream_{port0_upstream}
            {
                for (auto const& slave : slaves_)
                {
                    timed_.push_back(use_receive_times and slave.hasReceiveTimes());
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

            bool timed;
            std::optional<std::vector<Attachment>> solution;
            std::optional<std::pair<std::size_t, uint8_t>> ring_closure;  // slave and port of the chosen wiring wired back to the master
            std::vector<bool> ambiguous;
            bool truncated{false};

        private:
            std::vector<uint8_t> entryCandidates(std::size_t i) const
            {
                Slave const& slave = slaves_[i];
                uint8_t const open = slave.openPorts();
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
            result<nanoseconds> spanBehind(State const& state, std::size_t child) const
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
                        return unexpected{std::make_error_code(std::errc::no_such_file_or_directory)};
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

                result<nanoseconds> const behind = spanBehind(state, child);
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

            result<std::size_t> topmostPending(std::vector<Item> const& stack) const
            {
                for (std::size_t i = stack.size(); i > 0; --i)
                {
                    if (not stack[i - 1].complete)
                    {
                        return i - 1;
                    }
                }
                return unexpected{std::make_error_code(std::errc::no_such_file_or_directory)};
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
            // never fits.
            bool viable(State const& state) const
            {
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

            result<State> pop(State const& work, std::size_t slave, Shape const& shape) const
            {
                std::size_t const k = shape.pre_count;
                if (work.stack.size() < k)
                {
                    return unexpected{TopologyError::NO_MATCHING_WIRING};
                }

                State next = work;
                std::size_t const base = next.stack.size() - k;
                for (std::size_t i = 0; i < k; ++i)
                {
                    Item const& child = next.stack[base + i];
                    if (not child.complete)
                    {
                        return unexpected{TopologyError::NO_MATCHING_WIRING};
                    }
                    if (not attach(next, slave, shape.pre[i], child.slave))
                    {
                        return unexpected{TopologyError::RECEIVE_TIMES_MISMATCH};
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
                            if (popped and viable(*popped))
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

            result<Wiring> finish(State state) const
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
                            return unexpected{TopologyError::RECEIVE_TIMES_MISMATCH};
                        }
                    }
                    else if ((above + 1 == needed) and (not ring_closed))
                    {
                        // Last branch wired back to the redundancy port of the master: closed ring.
                        Item const& closing = state.stack[*pending];
                        closure = std::make_pair(closing.slave, closing.shape.post[needed - 1]);
                        if (not reduce(state, *pending, above))
                        {
                            return unexpected{TopologyError::RECEIVE_TIMES_MISMATCH};
                        }
                        ring_closed = true;
                    }
                    else
                    {
                        return unexpected{TopologyError::NO_MATCHING_WIRING};
                    }
                }

                std::size_t master_links = state.stack.size();
                if (ring_closed)
                {
                    ++master_links;
                }
                if (master_links > 2)
                {
                    return unexpected{TopologyError::NO_MATCHING_WIRING};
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
                        result<Wiring> wiring = finish(std::move(state));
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
            std::size_t budget_{SEARCH_BUDGET};
        };

        // A slave without receive times is assumed entered through port 0 when it is open, the normal wiring,
        // unless no wiring fits. Receive times that fit no wiring cannot be trusted (e.g. a closed ring: the frame
        // never returns through the port wired to the master): then rebuild from the scan and the port states only.
        result<TopologySearch> findWiring(std::vector<Slave> const& slaves)
        {
            TopologyError error = TopologyError::NO_MATCHING_WIRING;
            for (bool use_receive_times : {true, false})
            {
                for (bool port0_upstream : {true, false})
                {
                    TopologySearch search{slaves, use_receive_times, port0_upstream};
                    search.run();
                    if (search.solution)
                    {
                        return search;
                    }

                    error = TopologyError::NO_MATCHING_WIRING;
                    if (search.truncated)
                    {
                        error = TopologyError::SEARCH_EXHAUSTED;
                    }
                }
            }
            return unexpected{error};
        }
    }


    char const* toString(TopologyError error)
    {
        switch (error)
        {
            case TopologyError::NO_OPEN_PORT:           { return "No open port on a slave - it should not exist in the bus"; }
            case TopologyError::NO_MATCHING_WIRING:     { return "No wiring matches the scan order and the port states"; }
            case TopologyError::SEARCH_EXHAUSTED:       { return "Topology search exhausted before finding a wiring that matches the scan"; }
            case TopologyError::RECEIVE_TIMES_MISMATCH: { return "A link does not fit the DC receive times"; }
        }
        return "unknown topology error";
    }


    std::error_category const& topology_error_category()
    {
        static TopologyErrorCategory category;
        return category;
    }


    std::error_code make_error_code(TopologyError e)
    {
        return {static_cast<int>(e), topology_error_category()};
    }


    result<std::unordered_map<uint16_t, TopologyLink>> getTopology(std::vector<Slave> const& slaves)
    {
        std::unordered_map<uint16_t, TopologyLink> topology;
        if (slaves.empty())
        {
            return topology;
        }
        for (auto const& slave : slaves)
        {
            if (slave.openPorts() == 0)
            {
                return unexpected{TopologyError::NO_OPEN_PORT};
            }
        }

        result<TopologySearch> const search = findWiring(slaves);
        if (not search)
        {
            return unexpected{search.error()};
        }

        std::vector<Attachment> const& chosen = *search->solution;
        for (std::size_t i = 0; i < slaves.size(); ++i)
        {
            TopologyLink link;
            link.parent = slaves[chosen[i].parent].address;
            link.parent_port = chosen[i].parent_port;
            link.entry_port = chosen[i].entry;
            link.ambiguous = search->ambiguous[i] or search->truncated;

            // Receive times were set aside: a slave they place on another entry port is not proven. On a closed
            // ring the port wired back to the master latches the other copy, so it is no evidence.
            if ((not search->timed) and slaves[i].hasReceiveTimes())
            {
                uint8_t const earliest = slaves[i].earliestPort();
                bool const closure_port = search->ring_closure and (search->ring_closure->first == i)
                                          and (search->ring_closure->second == earliest);
                if ((earliest != link.entry_port) and (not closure_port))
                {
                    link.ambiguous = true;
                }
            }
            topology[slaves[i].address] = link;
        }
        return topology;
    }
}
