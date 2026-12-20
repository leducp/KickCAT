// Distributed Clocks end-to-end tests: a real master Bus driving emulated slaves
// whose local clocks (drift injection, time control loop) derive from the mocked
// clock, so propagation delay measurement, offset compensation and drift
// convergence are fully deterministic.
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <memory>
#include <vector>

#include "mocks/EmulatedNetworkHelpers.h"
#include "mocks/Time.h"

#include "kickcat/Bus.h"
#include "kickcat/Diagnostics.h"
#include "kickcat/Link.h"
#include "kickcat/LoopbackSocket.h"
#include "kickcat/SocketNull.h"

using namespace kickcat;

namespace
{
    // Smallest EEPROM a Bus::init() boot needs: device emulation on (the ESC
    // mirrors AL_CONTROL into AL_STATUS), no mailbox, no PDO categories.
    std::vector<uint16_t> minimalEeprom()
    {
        std::vector<uint16_t> image(64, 0);
        image[0] = 0x0100;  // word 0 high byte -> ESC configuration: device emulation
        return image;
    }

    uint32_t timeDiffRaw(EmulatedESC& esc)
    {
        uint32_t raw = 0;
        esc.read(reg::DC_SYSTEM_TIME_DIFF, &raw, sizeof(raw));
        return raw;
    }

    uint32_t diffMagnitude(uint32_t raw)
    {
        return raw & 0x7FFFFFFF;
    }

    auto noop = [](DatagramState const&) {};
    auto acknowledge = [](DatagramHeader const*, uint8_t const*, uint16_t) { return DatagramState::OK; };
    auto ignore = [](DatagramState const&) {};

    bool checkDCSync(Bus& bus, nanoseconds threshold)
    {
        bus.sendDCSyncCheck(noop);
        bus.processAwaitingFrames();
        return bus.processDCSyncCheck(threshold) == DCSyncStatus::SYNCHRONIZED;
    }


    // Decorator over the segment socket: swallows outgoing frames carrying a datagram
    // matching (command, register offset), to inject frame loss in a specific bus phase.
    class DropFilterSocket final : public AbstractSocket
    {
    public:
        DropFilterSocket(std::shared_ptr<AbstractSocket> inner)
            : inner_(std::move(inner))
        {
        }

        void open(std::string const& iface) override { inner_->open(iface); }
        void setTimeout(nanoseconds timeout) override { inner_->setTimeout(timeout); }
        void close() noexcept override { inner_->close(); }
        int32_t read(void* data, int32_t size) override { return inner_->read(data, size); }

        int32_t write(void const* data, int32_t size) override
        {
            if ((drop_remaining != 0) and matches(data, size))
            {
                if (skip_remaining > 0)
                {
                    --skip_remaining;
                    return inner_->write(data, size);
                }
                if (drop_remaining > 0)
                {
                    --drop_remaining;
                }
                return size;    // swallowed: the frame never reaches the segment
            }
            return inner_->write(data, size);
        }

        Command  target_command{Command::NOP};
        uint16_t target_offset{0};
        int      drop_remaining{0};     // -1: drop forever
        int      skip_remaining{0};     // matching frames let through before dropping

    private:
        bool matches(void const* data, int32_t size)
        {
            Frame frame(data, size);
            frame.resetContext();
            while (true)
            {
                auto [header, payload, wkc] = frame.peekDatagram();
                if (header == nullptr)
                {
                    return false;
                }
                if ((header->command == target_command) and
                    (static_cast<uint16_t>(header->address >> 16) == target_offset))
                {
                    return true;
                }
            }
        }

        std::shared_ptr<AbstractSocket> inner_;
    };


    // Decorator over a socket: swallows received frames carrying a datagram matching (command, register offset),
    // to lose the answer of a datagram that reached the slaves.
    class ReplyDropSocket final : public AbstractSocket
    {
    public:
        ReplyDropSocket(std::shared_ptr<AbstractSocket> inner)
            : inner_(std::move(inner))
        {
        }

        void open(std::string const& iface) override { inner_->open(iface); }
        void setTimeout(nanoseconds timeout) override { inner_->setTimeout(timeout); }
        void close() noexcept override { inner_->close(); }
        int32_t write(void const* data, int32_t size) override { return inner_->write(data, size); }

        int32_t read(void* data, int32_t size) override
        {
            while (true)
            {
                int32_t const received = inner_->read(data, size);
                if ((received <= 0) or (drop_remaining == 0) or (not matches(data, received)))
                {
                    return received;
                }
                if (drop_remaining > 0)
                {
                    --drop_remaining;
                }
            }
        }

        Command  target_command{Command::NOP};
        uint16_t target_offset{0};
        int      drop_remaining{0};     // -1: drop forever

    private:
        bool matches(void const* data, int32_t size)
        {
            Frame frame(data, size);
            frame.resetContext();
            while (true)
            {
                auto [header, payload, wkc] = frame.peekDatagram();
                if (header == nullptr)
                {
                    return false;
                }
                if ((header->command == target_command) and
                    (static_cast<uint16_t>(header->address >> 16) == target_offset))
                {
                    return true;
                }
            }
        }

        std::shared_ptr<AbstractSocket> inner_;
    };


    // Decorator over a socket: counts the datagrams sent through it, per command and register offset, and the most
    // sent in one frame.
    class CountingSocket final : public AbstractSocket
    {
    public:
        CountingSocket(std::shared_ptr<AbstractSocket> inner)
            : inner_(std::move(inner))
        {
        }

        void open(std::string const& iface) override { inner_->open(iface); }
        void setTimeout(nanoseconds timeout) override { inner_->setTimeout(timeout); }
        void close() noexcept override { inner_->close(); }
        int32_t read(void* data, int32_t size) override { return inner_->read(data, size); }

        int32_t write(void const* data, int32_t size) override
        {
            Frame frame(data, size);
            frame.resetContext();
            while (true)
            {
                auto [header, payload, wkc] = frame.peekDatagram();
                if (header == nullptr)
                {
                    break;
                }
                std::pair<Command, uint16_t> const key{header->command, static_cast<uint16_t>(header->address >> 16)};
                ++sent[key];
                longest[key] = std::max<int>(longest[key], header->len);
            }
            return inner_->write(data, size);
        }

        int count(Command command, uint16_t offset)
        {
            return sent[{command, offset}];
        }

        std::map<std::pair<Command, uint16_t>, int> sent;
        std::map<std::pair<Command, uint16_t>, int> longest;

    private:
        std::shared_ptr<AbstractSocket> inner_;
    };


    // Decorator over a socket: answers the receive time reads (FPRD 0x0900) of one station with a working counter of
    // 0, as a 2-port ESC without DC does (ESC datasheet sec. I 9.1.2), and counts them.
    class NoReceiveTimesSocket final : public AbstractSocket
    {
    public:
        NoReceiveTimesSocket(std::shared_ptr<AbstractSocket> inner, uint16_t station)
            : inner_(std::move(inner))
            , station_(station)
        {
        }

        void open(std::string const& iface) override { inner_->open(iface); }
        void setTimeout(nanoseconds timeout) override { inner_->setTimeout(timeout); }
        void close() noexcept override { inner_->close(); }
        int32_t write(void const* data, int32_t size) override { return inner_->write(data, size); }

        int32_t read(void* data, int32_t size) override
        {
            int32_t const received = inner_->read(data, size);
            uint8_t* cursor = static_cast<uint8_t*>(data) + sizeof(EthernetHeader) + sizeof(EthercatHeader);
            uint8_t const* end = static_cast<uint8_t*>(data) + received;
            while ((received > 0) and ((cursor + sizeof(DatagramHeader)) <= end))
            {
                DatagramHeader header;
                std::memcpy(&header, cursor, sizeof(header));
                uint8_t* payload = cursor + sizeof(DatagramHeader);
                uint16_t const position = static_cast<uint16_t>(header.address & 0xFFFF);
                uint16_t const offset = static_cast<uint16_t>(header.address >> 16);
                if ((header.command == Command::FPRD) and (position == station_) and (offset == reg::DC_RECEIVED_TIME))
                {
                    std::memset(payload, 0, header.len + sizeof(uint16_t));
                    ++reads;
                }
                if (not header.multiple)
                {
                    break;
                }
                cursor = payload + header.len + sizeof(uint16_t);
            }
            return received;
        }

        int reads{0};

    private:
        std::shared_ptr<AbstractSocket> inner_;
        uint16_t station_;
    };


    // Bus exposing what the cyclic FRMW captured.
    class ProbeBus final : public Bus
    {
    public:
        using Bus::Bus;
        bool referenceCaptured() const { return last_ref_time_valid_; }
        nanoseconds prefillShift() const { return dc_prefill_shift_; }
        uint64_t relayedReference() const { return relay_ref_time_; }
    };


    // Bus over a single in-process segment (LoopbackSocket).
    class DcBusTest : public testing::Test
    {
    protected:
        void createSlaves(size_t n, nanoseconds forwarding_delay)
        {
            resetMockClock();
            slaves_ = makeSlaves(n);
            for (auto& s : slaves_)
            {
                s->loadEeprom(minimalEeprom());
                s->setForwardingDelay(forwarding_delay);
            }
            socket_ = std::make_shared<LoopbackSocket>(pointers(slaves_), [](){});
            filter_ = std::make_shared<DropFilterSocket>(socket_);
            link_   = std::make_shared<Link>(filter_, std::make_shared<SocketNull>(), [](){});
            link_->setTimeout(2ms);
            bus_ = std::make_unique<Bus>(link_);
            bus_->configureWaitLatency(0ns, 0ns);
        }

        void initBus()
        {
            bus_->init();
        }

        EmulatedESC& escOf(Slave const& slave)
        {
            for (auto& esc : slaves_)
            {
                uint16_t address = 0;
                esc->read(reg::STATION_ADDR, &address, sizeof(address));
                if (address == slave.address)
                {
                    return *esc;
                }
            }
            throw std::runtime_error("no emulated ESC at this station address");
        }

        nanoseconds ecatReceivedTime(Slave const& slave)
        {
            uint64_t raw = 0;
            escOf(slave).read(reg::DC_ECAT_RECEIVED_TIME, &raw, sizeof(raw));
            return nanoseconds(raw);
        }

        Slave const& dcReference()
        {
            for (auto const& slave : bus_->slaves())
            {
                if (slave.isDCSupport())
                {
                    return slave;
                }
            }
            throw std::runtime_error("no DC slave on the bus");
        }

        // Ground truth: the EPU latch offset of each slave from the reference clock, as the emulator
        // physically latched it (no drift configured, so local clocks share the same base).
        void expectDelaysMatchLatches()
        {
            auto& slaves = bus_->slaves();
            nanoseconds const ref = ecatReceivedTime(dcReference());
            for (size_t i = 0; i < slaves.size(); ++i)
            {
                if (not slaves[i].isDCSupport())
                {
                    continue;
                }
                int64_t const latched = (ecatReceivedTime(slaves[i]) - ref).count();
                EXPECT_EQ(latched, slaves[i].delay.count()) << "bus slave " << i;

                uint32_t delay_reg = 0;
                escOf(slaves[i]).read(reg::DC_SYSTEM_TIME_DELAY, &delay_reg, sizeof(delay_reg));
                EXPECT_EQ(static_cast<uint32_t>(latched), delay_reg) << "bus slave " << i << " DC_SYSTEM_TIME_DELAY";
            }
        }

        void disableDC(size_t node)
        {
            uint16_t features = 0;
            slaves_[node]->read(reg::ESC_FEATURES, &features, sizeof(features));
            features = static_cast<uint16_t>(features & ~ESC::feature::DC_AVAILABLE);
            slaves_[node]->write(reg::ESC_FEATURES, &features, sizeof(features));
        }

        uint16_t addressOf(size_t node)
        {
            uint16_t address = 0;
            slaves_[node]->read(reg::STATION_ADDR, &address, sizeof(address));
            return address;
        }

        // Expected wiring per node: {parent node, parent port, entry port}; a node that is its own parent is
        // linked to the master.
        void expectTopology(std::vector<std::array<size_t, 3>> const& expected, std::vector<size_t> const& ambiguous = {})
        {
            auto topology = getTopology(bus_->slaves());
            ASSERT_EQ(expected.size(), topology.size());
            for (size_t node = 0; node < expected.size(); ++node)
            {
                TopologyLink const& link = topology.at(addressOf(node));
                EXPECT_EQ(addressOf(expected[node][0]), link.parent) << "node " << node;
                if (expected[node][0] != node)
                {
                    EXPECT_EQ(expected[node][1], link.parent_port) << "node " << node;
                }
                EXPECT_EQ(expected[node][2], link.entry_port) << "node " << node;
                bool const expect_ambiguous = std::find(ambiguous.begin(), ambiguous.end(), node) != ambiguous.end();
                EXPECT_EQ(expect_ambiguous, link.ambiguous) << "node " << node;
            }
        }

        // Bus position of each emulated node, to check the scan order.
        std::vector<size_t> scanOrder()
        {
            std::vector<size_t> order;
            for (auto const& slave : bus_->slaves())
            {
                EmulatedESC* target = &escOf(slave);
                for (size_t node = 0; node < slaves_.size(); ++node)
                {
                    if (slaves_[node].get() == target)
                    {
                        order.push_back(node);
                    }
                }
            }
            return order;
        }

        std::vector<std::unique_ptr<EmulatedESC>> slaves_;
        std::shared_ptr<LoopbackSocket> socket_;
        std::shared_ptr<DropFilterSocket> filter_;
        std::shared_ptr<Link> link_;
        std::unique_ptr<Bus> bus_;
    };


    // Bus over a redundant ring (two PhysicalSockets), for the split-ring DC test.
    class DcRingTest : public testing::Test
    {
    protected:
        void SetUp() override
        {
            createRing(3);
        }

        // Line of `n` slaves closed into a ring on the tail slave's port 1. Same forwarding delay everywhere: the
        // delay computation assumes identical ESCs (ESC datasheet sec. I 9.1.2.2).
        void createRing(size_t n, nanoseconds forwarding_delay = 300ns)
        {
            resetMockClock();
            slaves_ = makeSlaves(n);
            for (auto& s : slaves_)
            {
                s->loadEeprom(minimalEeprom());
                s->setForwardingDelay(forwarding_delay);
            }
            net_ = std::make_unique<EmulatedNetwork>(pointers(slaves_));
            net_->setRedundancyInjection(n - 1, 1); // close the ring on the tail slave

            socket_nominal_    = std::make_shared<PhysicalSocket>(*net_, NIC::NOMINAL);
            socket_redundancy_ = std::make_shared<PhysicalSocket>(*net_, NIC::REDUNDANCY);
            socket_nominal_->setPeer(socket_redundancy_.get());
            socket_redundancy_->setPeer(socket_nominal_.get());
            relink(socket_nominal_, socket_redundancy_);
        }

        void relink(std::shared_ptr<AbstractSocket> nominal, std::shared_ptr<AbstractSocket> redundancy)
        {
            link_ = std::make_shared<Link>(nominal, redundancy, [](){});
            bus_ = std::make_unique<Bus>(link_);
            bus_->configureWaitLatency(0ns, 0ns);
        }

        void disableDC(size_t node)
        {
            uint16_t features = 0;
            slaves_[node]->read(reg::ESC_FEATURES, &features, sizeof(features));
            features = static_cast<uint16_t>(features & ~ESC::feature::DC_AVAILABLE);
            slaves_[node]->write(reg::ESC_FEATURES, &features, sizeof(features));
        }

        std::vector<int64_t> delayRegisters()
        {
            std::vector<int64_t> delays;
            for (size_t node = 0; node < slaves_.size(); ++node)
            {
                delays.push_back(delayRegister(node));
            }
            return delays;
        }

        bool loopsOpen()
        {
            for (size_t node = 0; node < slaves_.size(); ++node)
            {
                if ((readEsc<uint16_t>(node, reg::ESC_DL_CONTROL) & 0xFF00) != 0)
                {
                    return false;
                }
            }
            return true;
        }

        Slave& busSlaveOf(size_t node)
        {
            uint16_t address = 0;
            slaves_[node]->read(reg::STATION_ADDR, &address, sizeof(address));
            for (auto& slave : bus_->slaves())
            {
                if (slave.address == address)
                {
                    return slave;
                }
            }
            throw std::runtime_error("no bus slave at this station address");
        }

        void runCycles(int count)
        {
            for (int i = 0; i < count; ++i)
            {
                bus_->processDataWrite(noop);
            }
        }

        template<typename T>
        T readEsc(size_t node, uint16_t address)
        {
            T value{};
            slaves_[node]->read(address, &value, sizeof(T));
            return value;
        }

        int64_t delayRegister(size_t node)
        {
            return static_cast<int32_t>(readEsc<uint32_t>(node, reg::DC_SYSTEM_TIME_DELAY));
        }

        int64_t epu(size_t node)
        {
            return static_cast<int64_t>(readEsc<uint64_t>(node, reg::DC_ECAT_RECEIVED_TIME));
        }

        int64_t receiveTime(size_t node, uint8_t port)
        {
            return readEsc<uint32_t>(node, static_cast<uint16_t>(reg::DC_RECEIVED_TIME + 4 * port));
        }

        // Ground truth on the ring as it is now: latch, then time every EPU passage from the master port that fed it
        // (head port 0 of node 0, tail port 1 of the last node), the reference being node 0 unless `reference` says.
        // Both copies leave the master together, so the delay of a slave fed by the redundancy port is its passage
        // from that port minus the reference passage from the nominal port. Drift free slaves only: the latched
        // local times then share one time base.
        void expectDelaysMatchRing(std::vector<size_t> const& tail, size_t reference = 0,
                                   std::vector<size_t> const& skip = {}, int64_t tolerance = 0)
        {
            uint8_t latch = 0;
            link_->addDatagram(Command::BWR, createAddress(0, reg::DC_RECEIVED_TIME), &latch, sizeof(latch),
                               [](DatagramHeader const*, uint8_t const*, uint16_t) { return DatagramState::OK; },
                               [](DatagramState const&) {});
            link_->processDatagrams();
            size_t const last = slaves_.size() - 1;
            auto fromPort = [&](size_t node)
            {
                bool const fed_by_tail = std::find(tail.begin(), tail.end(), node) != tail.end();
                if (fed_by_tail)
                {
                    return epu(node) - receiveTime(last, 1);
                }
                return epu(node) - receiveTime(0, 0);
            };
            int64_t const ref = fromPort(reference);
            for (size_t node = 0; node < slaves_.size(); ++node)
            {
                if (std::find(skip.begin(), skip.end(), node) != skip.end())
                {
                    continue;
                }
                EXPECT_LE(abs(fromPort(node) - ref - delayRegister(node)), tolerance) << "node " << node;
            }
        }

        // Every DC slave against the reference clock, at one instant.
        int64_t worstClockError(nanoseconds bias_of_tail, std::vector<size_t> const& tail, size_t reference = 0,
                                std::vector<size_t> const& skip = {})
        {
            nanoseconds const instant = since_ecat_epoch();
            nanoseconds const ref = slaves_[reference]->systemTimeAt(instant);
            int64_t worst = 0;
            for (size_t node = 0; node < slaves_.size(); ++node)
            {
                if ((node == reference) or (std::find(skip.begin(), skip.end(), node) != skip.end()))
                {
                    continue;
                }
                nanoseconds error = slaves_[node]->systemTimeAt(instant) - ref;
                if (std::find(tail.begin(), tail.end(), node) != tail.end())
                {
                    error -= bias_of_tail;
                }
                worst = std::max(worst, static_cast<int64_t>(abs(error.count())));
            }
            return worst;
        }

        std::vector<std::unique_ptr<EmulatedESC>> slaves_;
        std::unique_ptr<EmulatedNetwork> net_;
        std::shared_ptr<PhysicalSocket> socket_nominal_;
        std::shared_ptr<PhysicalSocket> socket_redundancy_;
        std::shared_ptr<Link> link_;
        std::unique_ptr<Bus> bus_;
    };

    // Ring slave as wired in the emulator: the port towards the nominal NIC and the one towards the redundancy NIC.
    struct RingHop
    {
        size_t  node;
        uint8_t entry;
        uint8_t exit;
    };

    // Redundant ring over two PhysicalSockets, broken at each link of the ring path in turn.
    class DcRingCutTest : public testing::Test
    {
    protected:
        void build(size_t count)
        {
            resetMockClock();
            escs_ = makeSlaves(count);
            for (auto& esc : escs_)
            {
                esc->loadEeprom(minimalEeprom());
                esc->setForwardingDelay(100ns);
            }
            net_ = std::make_unique<EmulatedNetwork>(pointers(escs_));
        }

        void start(std::vector<RingHop> const& ring)
        {
            ring_ = ring;
            net_->setInjection(ring_.front().node, ring_.front().entry);

            socket_nominal_    = std::make_shared<PhysicalSocket>(*net_, NIC::NOMINAL);
            socket_redundancy_ = std::make_shared<PhysicalSocket>(*net_, NIC::REDUNDANCY);
            socket_nominal_->setPeer(socket_redundancy_.get());
            socket_redundancy_->setPeer(socket_nominal_.get());
            link_ = std::make_shared<Link>(socket_nominal_, socket_redundancy_, [](){});
            bus_ = std::make_unique<Bus>(link_);
            bus_->configureWaitLatency(0ns, 0ns);
            // Measured with the ring opened at the tail, as a line: the receive times are round trips.
            bus_->init();
            bus_->fetchReceivedTimes();
            topology_ = getTopology(bus_->slaves());

            net_->setRedundancyInjection(ring_.back().node, ring_.back().exit);
        }

        uint16_t addressOf(size_t node)
        {
            uint16_t address = 0;
            escs_[node]->read(reg::STATION_ADDR, &address, sizeof(address));
            return address;
        }

        // Cut 0 is the cable from the nominal NIC, cut ring size the one to the redundancy NIC.
        void setCut(size_t cut, bool broken)
        {
            if (cut == 0)
            {
                if (broken)
                {
                    net_->setInjection(EmulatedNetwork::NO_NODE, 0);
                }
                else
                {
                    net_->setInjection(ring_.front().node, ring_.front().entry);
                }
                socket_nominal_->cut_to_master = broken;
            }
            else if (cut == ring_.size())
            {
                if (broken)
                {
                    net_->setRedundancyInjection(EmulatedNetwork::NO_NODE, 0);
                }
                else
                {
                    net_->setRedundancyInjection(ring_.back().node, ring_.back().exit);
                }
                socket_redundancy_->cut_to_master = broken;
            }
            else
            {
                net_->setLinkState(ring_[cut - 1].node, ring_[cut].node, not broken);
            }
        }

        bool isCut(RingCut const& found, size_t cut)
        {
            if (cut == 0)
            {
                if (found.nominal_side)
                {
                    return false;
                }
            }
            else
            {
                RingHop const& hop = ring_[cut - 1];
                if ((not found.nominal_side) or (found.nominal_side->address != addressOf(hop.node))
                    or (found.nominal_side->port != hop.exit))
                {
                    return false;
                }
            }

            if (cut == ring_.size())
            {
                return not found.redundancy_side;
            }
            RingHop const& hop = ring_[cut];
            return found.redundancy_side and (found.redundancy_side->address == addressOf(hop.node))
                and (found.redundancy_side->port == hop.entry);
        }

        // On a broken ring each copy comes back on the NIC it was sent on; a copy that never comes back counts 0.
        uint16_t copyWkc(PhysicalSocket& socket, MAC const& src, Command command, uint32_t address, uint16_t size)
        {
            Frame frame;
            frame.addDatagram(0, command, address, nullptr, size);
            writeFrame(socket, frame, src);
            if (readFrame(socket, frame) <= 0)
            {
                return 0;
            }
            auto [header, data, wkc] = frame.nextDatagram();
            return wkc;
        }

        // Every counted slave is counted by exactly one copy, and the true cut is among the candidates: the only one when
        // `unique`.
        void expectEveryCutLocated(bool unique)
        {
            struct Probe
            {
                Command command;
                uint32_t address;
                uint16_t size;
                WkcIncrement increment;
            };
            std::vector<Probe> const probes
            {
                {Command::BRD,  createAddress(0, reg::TYPE), 1, countEverySlave},
                {Command::FRMW, createAddress(addressOf(ring_.front().node), reg::DC_SYSTEM_TIME), 8, countDCSlaves},
            };

            for (size_t cut = 0; cut <= ring_.size(); ++cut)
            {
                setCut(cut, true);
                for (auto const& probe : probes)
                {
                    uint16_t const nominal = copyWkc(*socket_nominal_, PRIMARY_IF_MAC,
                                                     probe.command, probe.address, probe.size);
                    uint16_t const redundancy = copyWkc(*socket_redundancy_, SECONDARY_IF_MAC,
                                                        probe.command, probe.address, probe.size);
                    uint32_t counted = 0;
                    for (auto const& slave : bus_->slaves())
                    {
                        counted += probe.increment(slave);
                    }
                    EXPECT_EQ(counted, static_cast<uint32_t>(nominal + redundancy))
                        << "cut " << cut << " " << toString(probe.command);

                    auto cuts = locateRingCut(bus_->slaves(), topology_,
                                              SlavePort{addressOf(ring_.front().node), ring_.front().entry},
                                              SlavePort{addressOf(ring_.back().node), ring_.back().exit},
                                              nominal, redundancy, probe.increment);
                    bool found = false;
                    for (auto const& candidate : cuts)
                    {
                        found = found or isCut(candidate, cut);
                    }
                    EXPECT_TRUE(found) << "cut " << cut << " " << toString(probe.command);
                    if (unique)
                    {
                        EXPECT_EQ(1u, cuts.size()) << "cut " << cut << " " << toString(probe.command);
                    }
                }
                setCut(cut, false);
            }
        }

        std::vector<std::unique_ptr<EmulatedESC>> escs_;
        std::unique_ptr<EmulatedNetwork> net_;
        std::shared_ptr<PhysicalSocket> socket_nominal_;
        std::shared_ptr<PhysicalSocket> socket_redundancy_;
        std::shared_ptr<Link> link_;
        std::unique_ptr<Bus> bus_;
        std::vector<RingHop> ring_;
        std::unordered_map<uint16_t, TopologyLink> topology_;
    };
}


TEST_F(DcBusTest, emulated_slaves_advertise_dc_support)
{
    createSlaves(3, 100ns);
    initBus();

    // DC support comes from the ESC feature register (0x0008), fetched by
    // Bus::fetchESC() - no EEPROM flag involved.
    for (auto& slave : bus_->slaves())
    {
        EXPECT_TRUE(slave.isDCSupport());
    }
}


TEST_F(DcBusTest, propagation_delay_line_topology)
{
    createSlaves(3, 100ns);
    initBus();
    bus_->enableDC(1ms, 0ns, 0ns);

    // Line with a 100ns store-and-forward delay per hop: each slave latches the
    // frame 100ns after its parent, and the measured delay must match exactly.
    auto& slaves = bus_->slaves();
    ASSERT_EQ(3u, slaves.size());
    EXPECT_EQ(0ns,   slaves[0].delay);
    EXPECT_EQ(100ns, slaves[1].delay);
    EXPECT_EQ(200ns, slaves[2].delay);

    // The measured delay is what landed in DC_SYSTEM_TIME_DELAY (0x928).
    for (size_t i = 0; i < slaves_.size(); ++i)
    {
        uint32_t delay_reg = 0;
        slaves_[i]->read(reg::DC_SYSTEM_TIME_DELAY, &delay_reg, sizeof(delay_reg));
        EXPECT_EQ(static_cast<uint32_t>(slaves[i].delay.count()), delay_reg) << "slave " << i;
    }
}


TEST_F(DcBusTest, receive_times_latched_in_processing_direction)
{
    createSlaves(2, 100ns);
    initBus();

    // ET1200 receive time latch mode left in forwarding direction (e.g. by a previous master).
    uint8_t mode = 1;
    slaves_[1]->write(reg::DC_RECEIVE_TIME_LATCH_MODE, &mode, sizeof(mode));

    bus_->fetchReceivedTimes();

    for (size_t i = 0; i < slaves_.size(); ++i)
    {
        slaves_[i]->read(reg::DC_RECEIVE_TIME_LATCH_MODE, &mode, sizeof(mode));
        EXPECT_EQ(0, mode) << "slave " << i;
    }
}


TEST_F(DcBusTest, propagation_delay_tree_topology)
{
    createSlaves(4, 100ns);

    // node0 is a junction: branch on port3 -> node2 -> node3, branch on port1 -> node1.
    // Physical processing order (port order 0->3->1->2): 0, 2, 3, 1.
    auto& net = socket_->network();
    net.connect(0, 3, 2, 0);
    net.connect(0, 1, 1, 0);
    net.connect(2, 1, 3, 0);
    net.setInjection(0, 0);

    initBus();
    bus_->enableDC(1ms, 0ns, 0ns);

    // Bus order is processing order: [node0, node2, node3, node1]. Latch offsets
    // with 100ns per hop: node2 at 100, node3 at 200; node1 only sees the frame
    // after the round trip through the port-3 branch (400ns) plus node0's
    // forwarding: 500.
    auto& slaves = bus_->slaves();
    ASSERT_EQ(4u, slaves.size());
    EXPECT_EQ(0ns,   slaves[0].delay);
    EXPECT_EQ(100ns, slaves[1].delay);
    EXPECT_EQ(200ns, slaves[2].delay);
    EXPECT_EQ(500ns, slaves[3].delay);
    expectDelaysMatchLatches();
    expectTopology({{0, 0, 0}, {0, 1, 0}, {0, 3, 0}, {2, 1, 0}});
}


TEST_F(DcBusTest, propagation_delay_reversed_slave_in_line)
{
    createSlaves(3, 100ns);

    // Master -> A.p0, A.p1 -> B.p1 (B reversed), B.p0 -> C.p0.
    // B is entered on port 1, so it processes the frame on the way back from C: scan order A, C, B.
    auto& net = socket_->network();
    net.connect(0, 1, 1, 1);
    net.connect(1, 0, 2, 0);
    net.setInjection(0, 0);

    initBus();
    bus_->enableDC(1ms, 0ns, 0ns);

    EXPECT_EQ((std::vector<size_t>{0, 2, 1}), scanOrder());

    auto& slaves = bus_->slaves();
    ASSERT_EQ(3u, slaves.size());
    EXPECT_EQ(0ns,   slaves[0].delay);   // A
    EXPECT_EQ(200ns, slaves[1].delay);   // C
    EXPECT_EQ(300ns, slaves[2].delay);   // B
    expectDelaysMatchLatches();
    expectTopology({{0, 0, 0}, {0, 1, 1}, {1, 0, 0}});
}


TEST_F(DcBusTest, propagation_delay_reversed_slave_with_branch)
{
    createSlaves(4, 100ns);

    // Master -> A.p0, A.p1 -> B.p1 (B reversed), B.p0 -> C.p0, B.p3 -> D.p0.
    // From port 1 B forwards 2 (closed) -> 0 (C, then EPU on the way back) -> 3 (D): scan order A, C, B, D.
    auto& net = socket_->network();
    net.connect(0, 1, 1, 1);
    net.connect(1, 0, 2, 0);
    net.connect(1, 3, 3, 0);
    net.setInjection(0, 0);

    initBus();
    bus_->enableDC(1ms, 0ns, 0ns);

    EXPECT_EQ((std::vector<size_t>{0, 2, 1, 3}), scanOrder());

    auto& slaves = bus_->slaves();
    ASSERT_EQ(4u, slaves.size());
    EXPECT_EQ(0ns,   slaves[0].delay);   // A
    EXPECT_EQ(200ns, slaves[1].delay);   // C
    EXPECT_EQ(300ns, slaves[2].delay);   // B
    EXPECT_EQ(400ns, slaves[3].delay);   // D
    expectDelaysMatchLatches();
    expectTopology({{0, 0, 0}, {0, 1, 1}, {1, 0, 0}, {1, 3, 0}});
}


TEST_F(DcBusTest, propagation_delay_reversed_junction)
{
    createSlaves(5, 100ns);

    // Master -> A.p0, A.p1 -> B.p1 (B reversed junction), B.p2 -> C.p0, B.p0 -> D.p0, B.p3 -> E.p0.
    // From port 1 B forwards 2 (C) -> 0 (D, then EPU) -> 3 (E): scan order A, C, D, B, E.
    auto& net = socket_->network();
    net.connect(0, 1, 1, 1);
    net.connect(1, 2, 2, 0);
    net.connect(1, 0, 3, 0);
    net.connect(1, 3, 4, 0);
    net.setInjection(0, 0);

    initBus();
    bus_->enableDC(1ms, 0ns, 0ns);

    EXPECT_EQ((std::vector<size_t>{0, 2, 3, 1, 4}), scanOrder());

    auto& slaves = bus_->slaves();
    ASSERT_EQ(5u, slaves.size());
    EXPECT_EQ(0ns,   slaves[0].delay);   // A
    EXPECT_EQ(200ns, slaves[1].delay);   // C
    EXPECT_EQ(400ns, slaves[2].delay);   // D
    EXPECT_EQ(500ns, slaves[3].delay);   // B
    EXPECT_EQ(600ns, slaves[4].delay);   // E
    expectDelaysMatchLatches();
    expectTopology({{0, 0, 0}, {0, 1, 1}, {1, 2, 0}, {1, 0, 0}, {1, 3, 0}});
}


TEST_F(DcBusTest, propagation_delay_line_with_non_dc_slave)
{
    createSlaves(3, 100ns);
    disableDC(1);

    initBus();
    bus_->enableDC(1ms, 0ns, 0ns);

    auto& slaves = bus_->slaves();
    ASSERT_EQ(3u, slaves.size());
    EXPECT_FALSE(slaves[1].isDCSupport());
    EXPECT_EQ(0ns,   slaves[0].delay);
    EXPECT_EQ(200ns, slaves[2].delay);
    expectDelaysMatchLatches();
}


TEST_F(DcBusTest, propagation_delay_reversed_slave_behind_non_dc_slave)
{
    createSlaves(4, 100ns);
    disableDC(1);

    // Master -> A.p0, A.p1 -> N.p0 (non-DC), N.p1 -> B.p1 (B reversed), B.p0 -> C.p0: scan order A, N, C, B.
    auto& net = socket_->network();
    net.connect(0, 1, 1, 0);
    net.connect(1, 1, 2, 1);
    net.connect(2, 0, 3, 0);
    net.setInjection(0, 0);

    initBus();
    bus_->enableDC(1ms, 0ns, 0ns);

    EXPECT_EQ((std::vector<size_t>{0, 1, 3, 2}), scanOrder());

    auto& slaves = bus_->slaves();
    ASSERT_EQ(4u, slaves.size());
    EXPECT_FALSE(slaves[1].isDCSupport());
    EXPECT_EQ(0ns,   slaves[0].delay);   // A
    EXPECT_EQ(300ns, slaves[2].delay);   // C
    EXPECT_EQ(400ns, slaves[3].delay);   // B
    expectDelaysMatchLatches();
    // N has no receive times: Master -> A.p0, A.p1 -> B.p1, B.p0 -> N.p0, N.p1 -> C.p0 gives the same scan.
    expectTopology({{0, 0, 0}, {0, 1, 0}, {1, 1, 1}, {2, 0, 0}}, {1, 2, 3});
}


TEST_F(DcBusTest, propagation_delay_reversed_slave_with_branch_non_dc_child)
{
    createSlaves(4, 100ns);
    disableDC(2);

    // Master -> A.p0, A.p1 -> B.p1 (B reversed), B.p0 -> C.p0 (non-DC), B.p3 -> D.p0: scan order A, C, B, D.
    auto& net = socket_->network();
    net.connect(0, 1, 1, 1);
    net.connect(1, 0, 2, 0);
    net.connect(1, 3, 3, 0);
    net.setInjection(0, 0);

    initBus();
    bus_->enableDC(1ms, 0ns, 0ns);

    EXPECT_EQ((std::vector<size_t>{0, 2, 1, 3}), scanOrder());

    auto& slaves = bus_->slaves();
    ASSERT_EQ(4u, slaves.size());
    EXPECT_FALSE(slaves[1].isDCSupport());
    EXPECT_EQ(0ns,   slaves[0].delay);   // A
    EXPECT_EQ(300ns, slaves[2].delay);   // B
    EXPECT_EQ(400ns, slaves[3].delay);   // D
    expectDelaysMatchLatches();
    expectTopology({{0, 0, 0}, {0, 1, 1}, {1, 0, 0}, {1, 3, 0}});
}


TEST_F(DcBusTest, propagation_delay_reversed_leaf_with_port0_closed)
{
    createSlaves(2, 100ns);

    // Master -> A.p0, A.p1 -> B.p1 (B reversed), B.p0 unconnected: B's EPU sees the frame through the closed port 0 loop.
    auto& net = socket_->network();
    net.connect(0, 1, 1, 1);
    net.setInjection(0, 0);

    initBus();
    bus_->enableDC(1ms, 0ns, 0ns);

    EXPECT_EQ((std::vector<size_t>{0, 1}), scanOrder());

    auto& slaves = bus_->slaves();
    ASSERT_EQ(2u, slaves.size());
    EXPECT_EQ(0ns,   slaves[0].delay);   // A
    EXPECT_EQ(200ns, slaves[1].delay);   // B
    expectDelaysMatchLatches();
    expectTopology({{0, 0, 0}, {0, 1, 1}});
}


// Same scan (Q, R, S, X), same port states, same entry ports: only the receive times tell the two wirings apart.
TEST_F(DcBusTest, reversed_slave_position_in_line_resolved_by_receive_times)
{
    for (int variant = 0; variant < 2; ++variant)
    {
        createSlaves(4, 100ns);     // nodes: 0 Q, 1 R, 2 X (reversed), 3 S
        auto& net = socket_->network();
        if (variant == 0)
        {
            // Q.p1 -> R.p0, R.p1 -> X.p1, X.p0 -> S.p0
            net.connect(0, 1, 1, 0);
            net.connect(1, 1, 2, 1);
            net.connect(2, 0, 3, 0);
        }
        else
        {
            // Q.p1 -> X.p1, X.p0 -> R.p0, R.p1 -> S.p0
            net.connect(0, 1, 2, 1);
            net.connect(2, 0, 1, 0);
            net.connect(1, 1, 3, 0);
        }
        net.setInjection(0, 0);

        initBus();
        bus_->enableDC(1ms, 0ns, 0ns);

        EXPECT_EQ((std::vector<size_t>{0, 1, 3, 2}), scanOrder()) << "variant " << variant;
        if (variant == 0)
        {
            expectTopology({{0, 0, 0}, {0, 1, 0}, {1, 1, 1}, {2, 0, 0}});
        }
        else
        {
            expectTopology({{0, 0, 0}, {2, 0, 0}, {0, 1, 1}, {1, 1, 0}});
        }
        expectDelaysMatchLatches();
    }
}


TEST_F(DcBusTest, enable_dc_leaves_the_loop_settings_alone)
{
    createSlaves(4, 100ns);
    initBus();

    // A port the application closed on purpose: not the DC measurement's business.
    uint16_t const closed = 0x0C00;
    writeRegister(*link_, bus_->slaves()[3].address, reg::ESC_DL_CONTROL, closed);
    bus_->enableDC(1ms, 0ns, 0ns);

    uint16_t control = 0;
    slaves_[3]->read(reg::ESC_DL_CONTROL, &control, sizeof(control));
    EXPECT_EQ(closed, control);
}


TEST_F(DcBusTest, enable_dc_configures_time_loop_and_sync0)
{
    createSlaves(3, 100ns);
    initBus();

    nanoseconds const cycle = 1ms;
    nanoseconds const shift = 500us;
    nanoseconds const delay = 100ms;
    nanoseconds const ret = bus_->enableDC(cycle, shift, delay);

    for (size_t i = 0; i < slaves_.size(); ++i)
    {
        auto& esc = *slaves_[i];

        // Time control loop setup: speed counter start then filter depths.
        uint16_t speed_start = 0;
        esc.read(reg::DC_SPEED_CNT_START, &speed_start, sizeof(speed_start));
        EXPECT_EQ(0x1000, speed_start);

        uint16_t filters = 0;
        esc.read(reg::DC_TIME_FILTER, &filters, sizeof(filters));
        EXPECT_EQ(0x0c00, filters);  // diff filter depth 0, speed counter filter depth 12

        // System time offset written (and consumed by the local clock): the local
        // copy of the system time of every slave tracks the master's clock.
        nanoseconds const master_now = since_ecat_epoch();
        nanoseconds const system_time = esc.localSystemTime();
        EXPECT_LT(abs((system_time - master_now).count()), duration_cast<nanoseconds>(20ms).count())
            << "slave " << i;

        // SYNC0: cyclic generation activated, start time in the future.
        uint8_t activation = 0;
        esc.read(reg::DC_SYNC_ACTIVATION, &activation, sizeof(activation));
        EXPECT_EQ(0x3, activation);

        uint32_t cycle_reg = 0;
        esc.read(reg::DC_SYNC0_CYCLE_TIME, &cycle_reg, sizeof(cycle_reg));
        EXPECT_EQ(static_cast<uint32_t>(cycle.count()), cycle_reg);

        uint64_t start_time = 0;
        esc.read(reg::DC_START_TIME, &start_time, sizeof(start_time));
        EXPECT_GT(static_cast<int64_t>(start_time), esc.localSystemTime().count()) << "slave " << i;

        // Pulse length (0x0982) is r/- from ECAT: the master must not touch it,
        // it stays at its reset value (EEPROM-owned on real hardware).
        uint16_t pulse_length = 0xFFFF;
        esc.read(reg::DC_SYNC_PULSE_LENGTH, &pulse_length, sizeof(pulse_length));
        EXPECT_EQ(0, pulse_length);

        // The returned sync point is the DC start grid projected into the Timer's monotonic now()
        // domain: it sits near now(), not at wall/ECAT-epoch scale (the pre-split value that made
        // Timer sleep ~decades). The soft PLL trims the sub-cycle residual afterwards.
        if (i == 0)
        {
            nanoseconds const mono = now();
            EXPECT_LT(abs((ret - mono).count()), duration_cast<nanoseconds>(100ms).count());
            EXPECT_LT(ret.count(), to_unix_epoch(0ns).count());
        }
    }

    EXPECT_TRUE(checkDCSync(*bus_, 10us));
}


TEST_F(DcBusTest, is_dc_synchronized_reads_per_slave_drift)
{
    // 3 DC slaves besides the reference: regression for the callback-captured
    // vector reallocation (with fewer than 3 the old bug never reallocated).
    createSlaves(4, 100ns);
    initBus();
    bus_->enableDC(1ms, 0ns, 0ns);

    // Plant distinct sign-magnitude values straight into 0x92C (PDI write does not
    // feed the time loop): readback must attribute each value to its own slave.
    uint32_t raw = 100;                 // slave 1: 100ns, local < received
    slaves_[1]->write(reg::DC_SYSTEM_TIME_DIFF, &raw, sizeof(raw));
    raw = 0x80000000u | 200;            // slave 2: 200ns, local >= received
    slaves_[2]->write(reg::DC_SYSTEM_TIME_DIFF, &raw, sizeof(raw));
    raw = 5000;                         // slave 3: 5us
    slaves_[3]->write(reg::DC_SYSTEM_TIME_DIFF, &raw, sizeof(raw));

    EXPECT_TRUE(checkDCSync(*bus_, 6us));
    EXPECT_FALSE(checkDCSync(*bus_, 4us));   // only slave 3 exceeds
    EXPECT_FALSE(checkDCSync(*bus_, 150ns)); // slaves 2 and 3 exceed
    EXPECT_TRUE(checkDCSync(*bus_, 5us));    // threshold is strict (> rejects)

    EXPECT_EQ(100ns,  bus_->slaves()[1].dc_time_diff.value());
    EXPECT_EQ(-200ns, bus_->slaves()[2].dc_time_diff.value());
    EXPECT_EQ(5us,    bus_->slaves()[3].dc_time_diff.value());
}


TEST_F(DcBusTest, dc_sync_check_reports_lost_frame_through_error_callback)
{
    createSlaves(4, 100ns);
    initBus();
    bus_->enableDC(1ms, 0ns, 0ns);
    ASSERT_TRUE(checkDCSync(*bus_, 10us));

    filter_->target_command = Command::FPRD;
    filter_->target_offset  = reg::DC_SYSTEM_TIME_DIFF;
    filter_->drop_remaining = 1;

    std::vector<DatagramState> errors;
    bus_->sendDCSyncCheck([&errors](DatagramState const& state) { errors.push_back(state); });
    EXPECT_NO_THROW(bus_->processAwaitingFrames());

    ASSERT_EQ(3u, errors.size());
    for (auto const& state : errors)
    {
        EXPECT_EQ(DatagramState::LOST, state);
    }

    // The values read by the previous check must not be reused.
    for (size_t i = 1; i < bus_->slaves().size(); ++i)
    {
        EXPECT_FALSE(bus_->slaves()[i].dc_time_diff.has_value()) << "slave " << i;
    }
    EXPECT_EQ(DCSyncStatus::UNKNOWN, bus_->processDCSyncCheck(10us));

    EXPECT_TRUE(checkDCSync(*bus_, 10us));
}


TEST_F(DcBusTest, dc_sync_check_cut_segment_reports_invalid_wkc)
{
    createSlaves(4, 100ns);
    initBus();
    bus_->enableDC(1ms, 0ns, 0ns);
    ASSERT_TRUE(checkDCSync(*bus_, 10us));

    socket_->network().setLinkState(1, 2, false);

    std::vector<DatagramState> errors;
    bus_->sendDCSyncCheck([&errors](DatagramState const& state) { errors.push_back(state); });
    EXPECT_NO_THROW(bus_->processAwaitingFrames());

    ASSERT_EQ(2u, errors.size());    // slaves 2 and 3 are behind the cut
    for (auto const& state : errors)
    {
        EXPECT_EQ(DatagramState::INVALID_WKC, state);
    }
    EXPECT_TRUE(bus_->slaves()[1].dc_time_diff.has_value());
    EXPECT_FALSE(bus_->slaves()[2].dc_time_diff.has_value());
    EXPECT_FALSE(bus_->slaves()[3].dc_time_diff.has_value());
    EXPECT_EQ(DCSyncStatus::UNKNOWN, bus_->processDCSyncCheck(10us));

    // A drift read back on the reachable side outranks the failed reads.
    uint32_t const raw = 5000;
    slaves_[1]->write(reg::DC_SYSTEM_TIME_DIFF, &raw, sizeof(raw));
    bus_->sendDCSyncCheck(noop);
    bus_->processAwaitingFrames();
    EXPECT_EQ(DCSyncStatus::NOT_SYNCHRONIZED, bus_->processDCSyncCheck(1us));
}


#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
TEST_F(DcBusTest, is_dc_synchronized_lost_frame_returns_false_without_throwing)
{
    createSlaves(4, 100ns);
    initBus();
    bus_->enableDC(1ms, 0ns, 0ns);
    EXPECT_TRUE(bus_->isDCSynchronized(10us));

    // Break the segment: slaves behind the cut no longer answer (wkc 0), which is
    // a per-datagram error, not an exception.
    socket_->network().setLinkState(1, 2, false);

    bool result = true;
    EXPECT_NO_THROW(result = bus_->isDCSynchronized(10us));
    EXPECT_FALSE(result);
}


TEST_F(DcBusTest, is_dc_synchronized_without_dc_leaves_queued_datagrams_alone)
{
    createSlaves(2, 100ns);
    initBus();

    bool processed = false;
    auto process = [&processed](DatagramHeader const*, uint8_t const*, uint16_t)
    {
        processed = true;
        return DatagramState::OK;
    };
    link_->addDatagram(Command::BRD, createAddress(0, reg::TYPE), nullptr, 1, process, noop);

    EXPECT_FALSE(bus_->isDCSynchronized(10us));
    EXPECT_FALSE(processed);
    link_->processDatagrams();
}
#pragma GCC diagnostic pop


TEST_F(DcBusTest, drift_compensation_converges_with_injected_drift)
{
    createSlaves(4, 100ns);

    // Asymmetric per-slave oscillator deviations: without the time control loop the
    // local clocks would diverge from the reference without bound.
    slaves_[1]->setClockDrift(80.0);
    slaves_[2]->setClockDrift(-120.0);
    slaves_[3]->setClockDrift(40.0);

    initBus();
    bus_->enableDC(1ms, 0ns, 0ns);

    // Static drift compensation (15000 FRMW frames in enableDC) absorbed the
    // injected drift: every slave tracks the reference within the loop's
    // steady-state error.
    EXPECT_TRUE(checkDCSync(*bus_, 10us));

    // Step disturbance: shift slave 1's system time by 50us through its offset
    // register. The next cycles must slew it back toward the reference.
    int64_t offset = 0;
    slaves_[1]->read(reg::DC_SYSTEM_TIME_OFFSET, &offset, sizeof(offset));
    offset += 50000;
    slaves_[1]->write(reg::DC_SYSTEM_TIME_OFFSET, &offset, sizeof(offset));

    bus_->processDataWrite(noop);   // cyclic path: appends the drift datagrams
    uint32_t const initial = diffMagnitude(timeDiffRaw(*slaves_[1]));
    EXPECT_GT(initial, 40000u);

    for (int i = 0; i < 30; ++i)
    {
        bus_->processDataWrite(noop);
    }

    uint32_t const final_mag = diffMagnitude(timeDiffRaw(*slaves_[1]));
    EXPECT_LT(final_mag, initial);
    EXPECT_LT(final_mag, 5000u);
    EXPECT_TRUE(checkDCSync(*bus_, 10us));
}


TEST_F(DcBusTest, slaves_follow_the_reference_clock_at_a_common_instant)
{
    createSlaves(4, 100ns);
    slaves_[1]->setClockDrift(40.0);
    slaves_[2]->setClockDrift(-60.0);
    slaves_[3]->setClockDrift(20.0);

    initBus();
    bus_->enableDC(1ms, 0ns, 0ns);
    for (int i = 0; i < 100; ++i)
    {
        bus_->processDataWrite(noop);
    }

    // The time control loop compares the local copy at the instant the FRMW passes each ESC: with the measured
    // delays, every local copy matches the reference one up to the drift accumulated since the last FRMW.
    nanoseconds const instant = since_ecat_epoch();
    nanoseconds const reference = slaves_[0]->systemTimeAt(instant);
    for (size_t i = 1; i < slaves_.size(); ++i)
    {
        EXPECT_LT(abs((slaves_[i]->systemTimeAt(instant) - reference).count()), 1000) << "slave " << i;
    }
}


TEST_F(DcBusTest, enable_dc_retries_lost_start_time_read)
{
    createSlaves(3, 100ns);
    initBus();

    // The FPRD of DC_SYSTEM_TIME (SYNC0 start time computation) only happens in this
    // phase: lose it twice, the bounded retry must absorb the losses.
    filter_->target_command = Command::FPRD;
    filter_->target_offset  = reg::DC_SYSTEM_TIME;
    filter_->drop_remaining = 2;

    EXPECT_NO_THROW(bus_->enableDC(1ms, 0ns, 100ms));
    EXPECT_EQ(0, filter_->drop_remaining);

    // The start time was computed from an actual readback, not from zero.
    uint64_t start_time = 0;
    slaves_[0]->read(reg::DC_START_TIME, &start_time, sizeof(start_time));
    EXPECT_GT(static_cast<int64_t>(start_time), slaves_[0]->localSystemTime().count());
}


TEST_F(DcBusTest, enable_dc_throws_when_start_time_read_keeps_failing)
{
    createSlaves(3, 100ns);
    initBus();

    filter_->target_command = Command::FPRD;
    filter_->target_offset  = reg::DC_SYSTEM_TIME;
    filter_->drop_remaining = -1;   // every attempt is lost

    EXPECT_THROW(bus_->enableDC(1ms, 0ns, 0ns), ErrorDatagram);
}


TEST_F(DcRingTest, split_ring_tail_segment_keeps_tracking_the_reference_time)
{
    // Drifting tail slaves: after the split they are cut from the reference clock
    // (slave 0) and only see the FRMW copy injected on the redundancy NIC. The
    // FRMW prefill (reference time relayed by the master) must keep them disciplined
    // instead of slamming their system time toward zero.
    slaves_[1]->setClockDrift(80.0);
    slaves_[2]->setClockDrift(-120.0);

    bus_->init();
    bus_->enableDC(1ms, 0ns, 0ns);
    EXPECT_TRUE(checkDCSync(*bus_, 10us));

    net_->setLinkState(0, 1, false);
    ASSERT_FALSE(net_->ringIntact());

    // The switch to the redundancy copy is a millisecond scale step under the mocked
    // clock (1ms per call); the loop slews it away at the speed-counter-start bound
    // (~4us per cycle).
    for (int i = 0; i < 400; ++i)
    {
        bus_->processDataWrite(noop);
    }

    nanoseconds const master_now = since_ecat_epoch();
    for (size_t i = 1; i < slaves_.size(); ++i)
    {
        // Still near the reference time, bound to master time at init (a zero payload
        // would leave an offset of ~26 years of ecat epoch, and a saturated 0x92C of ~2.1s).
        EXPECT_LT(abs((slaves_[i]->localSystemTime() - master_now).count()),
                  duration_cast<nanoseconds>(20ms).count()) << "slave " << i;
        EXPECT_LT(diffMagnitude(timeDiffRaw(*slaves_[i])), 10000u) << "slave " << i;
    }

    // The master-side view agrees: both frame copies are routed each cycle and the
    // tail slaves still report synchronized.
    EXPECT_TRUE(checkDCSync(*bus_, 10us));
}


TEST_F(DcRingTest, topology_of_a_ring_split_before_init)
{
    // Ring cut between node 0 and node 1: node 0 is reached from the nominal NIC, the tail from the redundancy
    // NIC on node 2 port 1, which reaches node 1 on port 1 too (its port 0 faces the cut).
    net_->setLinkState(0, 1, false);
    ASSERT_FALSE(net_->ringIntact());

    bus_->init();
    bus_->fetchReceivedTimes();
    auto topology = getTopology(bus_->slaves());
    ASSERT_EQ(3u, topology.size());

    TopologyLink const& head = topology.at(busSlaveOf(0).address);
    EXPECT_EQ(busSlaveOf(0).address, head.parent);
    EXPECT_EQ(0, head.entry_port);

    TopologyLink const& tail = topology.at(busSlaveOf(2).address);
    EXPECT_EQ(busSlaveOf(2).address, tail.parent);
    EXPECT_EQ(1, tail.entry_port);

    TopologyLink const& middle = topology.at(busSlaveOf(1).address);
    EXPECT_EQ(busSlaveOf(2).address, middle.parent);
    EXPECT_EQ(0, middle.parent_port);
    EXPECT_EQ(1, middle.entry_port);

    for (auto const& [address, link] : topology)
    {
        EXPECT_FALSE(link.ambiguous) << "slave " << address;
    }
}


TEST_F(DcRingTest, topology_of_a_closed_ring)
{
    bus_->init();
    bus_->fetchReceivedTimes();
    auto topology = getTopology(bus_->slaves());
    ASSERT_EQ(3u, topology.size());

    EXPECT_EQ(busSlaveOf(0).address, topology.at(busSlaveOf(0).address).parent);
    EXPECT_EQ(busSlaveOf(0).address, topology.at(busSlaveOf(1).address).parent);
    EXPECT_EQ(busSlaveOf(1).address, topology.at(busSlaveOf(2).address).parent);
    for (auto const& [address, link] : topology)
    {
        EXPECT_EQ(0, link.entry_port) << "slave " << address;
        EXPECT_FALSE(link.ambiguous) << "slave " << address;
    }
}


TEST_F(DcRingCutTest, locate_every_cut_of_a_plain_ring)
{
    build(5);
    start({{0, 0, 1}, {1, 0, 1}, {2, 0, 1}, {3, 0, 1}, {4, 0, 1}});
    expectEveryCutLocated(true);
}


// The ring goes back to the redundancy NIC through port 3 of the tail: that port exists on the ESC.
TEST_F(DcRingCutTest, locate_every_cut_of_a_ring_closing_on_port_3)
{
    build(4);
    net_->connect(0, 1, 1, 0);
    net_->connect(1, 1, 2, 0);
    net_->connect(2, 1, 3, 0);
    start({{0, 0, 1}, {1, 0, 1}, {2, 0, 1}, {3, 0, 3}});
    expectEveryCutLocated(true);
}


// H.p1 -> J1.p0, J1.p3 -> B1 -> B2, J1.p1 -> J2.p0, J2.p3 -> L, J2.p1 -> X.p1 (X reversed), X.p0 -> Y, J2.p2 -> T.p0,
// T.p1 -> redundancy NIC. A cut moves whole branches to one side. The junctions have no DC: the FRMW skips them.
TEST_F(DcRingCutTest, locate_every_cut_of_a_ring_with_junctions)
{
    build(9);   // nodes: 0 H, 1 J1, 2 B1, 3 B2, 4 J2, 5 L, 6 Y, 7 X, 8 T
    for (size_t junction : {1, 4})
    {
        uint16_t features = 0;
        escs_[junction]->read(reg::ESC_FEATURES, &features, sizeof(features));
        features = static_cast<uint16_t>(features & ~ESC::feature::DC_AVAILABLE);
        escs_[junction]->write(reg::ESC_FEATURES, &features, sizeof(features));
    }
    net_->connect(0, 1, 1, 0);
    net_->connect(1, 3, 2, 0);
    net_->connect(2, 1, 3, 0);
    net_->connect(1, 1, 4, 0);
    net_->connect(4, 3, 5, 0);
    net_->connect(4, 1, 7, 1);
    net_->connect(7, 0, 6, 0);
    net_->connect(4, 2, 8, 0);
    start({{0, 0, 1}, {1, 0, 1}, {4, 0, 2}, {8, 0, 1}});

    std::array<size_t, 9> const parent{0, 0, 1, 2, 1, 4, 7, 4, 4};
    for (size_t node = 0; node < parent.size(); ++node)
    {
        TopologyLink const& link = topology_.at(addressOf(node));
        ASSERT_EQ(addressOf(parent[node]), link.parent) << "node " << node;
        ASSERT_FALSE(link.ambiguous) << "node " << node;
    }
    ASSERT_EQ(1, topology_.at(addressOf(7)).entry_port);
    expectEveryCutLocated(true);
}


// Five junctions in a row, each with a side branch whose first slave is reversed and followed by a long line:
// every reversed slave could take any suffix of its line, only the receive times tell which. Must resolve without
// exhausting the search. Over a queued socket: the bus needs several frames in flight.
TEST(DcTopologyTest, many_reversed_branches_resolve_quickly)
{
    constexpr size_t JUNCTIONS = 5;
    constexpr size_t LINE = 20;
    constexpr size_t BRANCH = LINE + 2;                  // reversed slave, line, leaf
    constexpr size_t NODES = JUNCTIONS * (BRANCH + 1) + 1;

    resetMockClock();
    auto escs = makeSlaves(NODES);
    for (auto& esc : escs)
    {
        esc->loadEeprom(minimalEeprom());
        esc->setForwardingDelay(100ns);
    }
    EmulatedNetwork net(pointers(escs));

    // Node layout: junction i at i * (BRANCH + 1), its branch right after; the backbone ends on a leaf.
    // Expected per node: {parent node, parent port, entry port}.
    std::vector<std::array<size_t, 3>> expected(NODES);
    expected[0] = {0, 0, 0};
    for (size_t i = 0; i < JUNCTIONS; ++i)
    {
        size_t const junction = i * (BRANCH + 1);
        size_t const reversed = junction + 1;
        size_t const next = junction + BRANCH + 1;

        net.connect(junction, 1, next, 0);
        expected[next] = {junction, 1, 0};

        net.connect(junction, 3, reversed, 1);
        expected[reversed] = {junction, 3, 1};
        net.connect(reversed, 0, reversed + 1, 0);
        expected[reversed + 1] = {reversed, 0, 0};
        for (size_t k = reversed + 1; k < reversed + LINE + 1; ++k)
        {
            net.connect(k, 1, k + 1, 0);
            expected[k + 1] = {k, 1, 0};
        }
    }
    net.setInjection(0, 0);

    auto socket = std::make_shared<PhysicalSocket>(net, NIC::NOMINAL);
    auto link = std::make_shared<Link>(socket, std::make_shared<SocketNull>(), [](){});
    Bus bus(link);
    bus.configureWaitLatency(0ns, 0ns);
    bus.init();
    bus.enableDC(1ms, 0ns, 0ns);

    std::vector<uint16_t> address(NODES);
    for (size_t node = 0; node < NODES; ++node)
    {
        escs[node]->read(reg::STATION_ADDR, &address[node], sizeof(uint16_t));
    }

    auto topology = getTopology(bus.slaves());
    ASSERT_EQ(NODES, topology.size());
    for (size_t node = 0; node < NODES; ++node)
    {
        TopologyLink const& found = topology.at(address[node]);
        EXPECT_EQ(address[expected[node][0]], found.parent) << "node " << node;
        if (expected[node][0] != node)
        {
            EXPECT_EQ(expected[node][1], found.parent_port) << "node " << node;
        }
        EXPECT_EQ(expected[node][2], found.entry_port) << "node " << node;
        EXPECT_FALSE(found.ambiguous) << "node " << node;
    }

    uint64_t ref = 0;
    escs[0]->read(reg::DC_ECAT_RECEIVED_TIME, &ref, sizeof(ref));
    for (auto const& slave : bus.slaves())
    {
        size_t node = 0;
        while (address[node] != slave.address)
        {
            ++node;
        }
        uint64_t epu = 0;
        escs[node]->read(reg::DC_ECAT_RECEIVED_TIME, &epu, sizeof(epu));
        EXPECT_EQ(static_cast<int64_t>(epu - ref), slave.delay.count()) << "node " << node;
    }
}


// Master -> X.p1 (X reversed), X.p0 -> J.p0, J.p1 -> T1 -> T2, J.p2 -> D: scan J, T1, T2, D, X. X has to take the
// whole junction, which only closes once T1 has taken T2.
TEST_F(DcBusTest, topology_of_a_reversed_slave_in_front_of_a_junction)
{
    createSlaves(5, 100ns);     // nodes: 0 X, 1 J, 2 T1, 3 T2, 4 D
    auto& net = socket_->network();
    net.connect(0, 0, 1, 0);
    net.connect(1, 1, 2, 0);
    net.connect(2, 1, 3, 0);
    net.connect(1, 2, 4, 0);
    net.setInjection(0, 1);

    initBus();
    bus_->enableDC(1ms, 0ns, 0ns);

    EXPECT_EQ((std::vector<size_t>{1, 2, 3, 4, 0}), scanOrder());
    expectTopology({{0, 0, 1}, {0, 0, 0}, {1, 1, 0}, {2, 1, 0}, {1, 2, 0}});
    expectDelaysMatchLatches();
}


// Q.p1 -> X.p1 (X reversed), X.p0 -> R.p0, R.p1 -> N.p0 (non-DC), N.p1 -> S.p0: scan Q, R, N, S, X.
// R's branch is too short to hold X behind N, even though N has no receive times.
TEST_F(DcBusTest, topology_bounds_a_branch_through_a_slave_without_receive_times)
{
    createSlaves(5, 100ns);     // nodes: 0 Q, 1 X, 2 R, 3 N, 4 S
    disableDC(3);
    auto& net = socket_->network();
    net.connect(0, 1, 1, 1);
    net.connect(1, 0, 2, 0);
    net.connect(2, 1, 3, 0);
    net.connect(3, 1, 4, 0);
    net.setInjection(0, 0);

    initBus();
    bus_->enableDC(1ms, 0ns, 0ns);

    EXPECT_EQ((std::vector<size_t>{0, 2, 3, 4, 1}), scanOrder());
    expectTopology({{0, 0, 0}, {0, 1, 1}, {1, 0, 0}, {2, 1, 0}, {3, 1, 0}});
    expectDelaysMatchLatches();
}


// Root junction without DC: J.p3 -> A -> B, J.p1 -> C. A junction still latches its receive times (ESC datasheet
// sec. I 9.1.2), so every DC slave is timed from the reference A, C included.
TEST_F(DcBusTest, propagation_delay_behind_a_root_junction_without_dc)
{
    createSlaves(4, 100ns);     // nodes: 0 J, 1 A, 2 B, 3 C
    disableDC(0);
    auto& net = socket_->network();
    net.connect(0, 3, 1, 0);
    net.connect(1, 1, 2, 0);
    net.connect(0, 1, 3, 0);
    net.setInjection(0, 0);

    initBus();
    bus_->enableDC(1ms, 0ns, 0ns);

    EXPECT_EQ((std::vector<size_t>{0, 1, 2, 3}), scanOrder());
    expectTopology({{0, 0, 0}, {0, 3, 0}, {1, 1, 0}, {0, 1, 0}});
    expectDelaysMatchLatches();
}



// Closed ring with a reversed slave on a branch: J.p3 -> X.p1 (X reversed), X.p0 -> L, J.p1 -> T, T.p1 -> redundancy
// NIC. The port wired back to the master latches the other copy, so the receive times are set aside: X must then be
// either placed right or flagged, never silently wrong.
TEST(DcTopologyTest, closed_ring_never_hides_a_reversed_slave)
{
    resetMockClock();
    auto escs = makeSlaves(4);     // nodes: 0 J, 1 X, 2 L, 3 T
    for (auto& esc : escs)
    {
        esc->loadEeprom(minimalEeprom());
        esc->setForwardingDelay(100ns);
    }
    EmulatedNetwork net(pointers(escs));
    net.connect(0, 3, 1, 1);
    net.connect(1, 0, 2, 0);
    net.connect(0, 1, 3, 0);
    net.setInjection(0, 0);
    net.setRedundancyInjection(3, 1);

    auto nominal = std::make_shared<PhysicalSocket>(net, NIC::NOMINAL);
    auto redundancy = std::make_shared<PhysicalSocket>(net, NIC::REDUNDANCY);
    nominal->setPeer(redundancy.get());
    redundancy->setPeer(nominal.get());
    auto link = std::make_shared<Link>(nominal, redundancy, [](){});
    Bus bus(link);
    bus.configureWaitLatency(0ns, 0ns);
    bus.init();
    bus.fetchReceivedTimes();

    std::vector<uint16_t> address(4);
    for (size_t node = 0; node < 4; ++node)
    {
        escs[node]->read(reg::STATION_ADDR, &address[node], sizeof(uint16_t));
    }

    auto topology = getTopology(bus.slaves());
    TopologyLink const& x = topology.at(address[1]);
    bool const placed_right = (x.parent == address[0]) and (x.parent_port == 3) and (x.entry_port == 1);
    EXPECT_TRUE(placed_right or x.ambiguous);
}


TEST_F(DcRingTest, closed_ring_delays_are_measured_on_the_opened_ring)
{
    createRing(5);
    bus_->init();
    ASSERT_TRUE(link_->isRingClosed());
    bus_->enableDC(1ms, 0ns, 0ns);

    // Delays of the line the ring becomes with the tail port closed: what the last measurement latched.
    for (size_t node = 0; node < slaves_.size(); ++node)
    {
        EXPECT_EQ(epu(node) - epu(0), busSlaveOf(node).delay.count()) << "node " << node;
        EXPECT_EQ(epu(node) - epu(0), delayRegister(node)) << "node " << node;
        EXPECT_EQ(0, readEsc<uint16_t>(node, reg::ESC_DL_CONTROL) & 0xFF02) << "node " << node << ": loop not reopened";
    }
    EXPECT_EQ(1200ns, busSlaveOf(4).delay);

    runCycles(2);
    EXPECT_TRUE(net_->ringIntact());
    EXPECT_TRUE(link_->isRingClosed());
    EXPECT_TRUE(checkDCSync(*bus_, 10ns));
}


TEST_F(DcRingTest, break_rewrites_the_tail_delays_and_heal_restores_them)
{
    createRing(5);
    bus_->init();
    bus_->enableDC(1ms, 0ns, 0ns);

    std::vector<int64_t> nominal;
    for (size_t node = 0; node < slaves_.size(); ++node)
    {
        nominal.push_back(delayRegister(node));
    }

    for (size_t cut = 0; cut + 1 < slaves_.size(); ++cut)
    {
        std::vector<size_t> tail;
        for (size_t node = cut + 1; node < slaves_.size(); ++node)
        {
            tail.push_back(node);
        }

        net_->setLinkState(cut, cut + 1, false);
        runCycles(3);
        expectDelaysMatchRing(tail);

        net_->setLinkState(cut, cut + 1, true);
        runCycles(2);
        for (size_t node = 0; node < slaves_.size(); ++node)
        {
            EXPECT_EQ(nominal[node], delayRegister(node)) << "cut " << cut << " node " << node;
        }
    }
}


TEST_F(DcRingTest, tail_keeps_the_reference_time_through_a_break)
{
    createRing(5, 2us);     // delays a break changes by several us
    slaves_[0]->setClockDrift(50.0);    // the reference runs away from the master clock
    slaves_[1]->setClockDrift(60.0);
    slaves_[3]->setClockDrift(-80.0);
    slaves_[4]->setClockDrift(40.0);
    // The redundancy copy is routed one mocked clock call (1 ms) after the nominal one: delaying the nominal copy by
    // that much puts both on the wire together, so the tail can be compared with the head without bias.
    net_->setSendLatency(false, 1ms);
    bus_->init();
    bus_->enableDC(1ms, 0ns, 0ns);
    runCycles(10);

    // Residuals: the drift accumulated between two FRMW, several ms apart under the mocked clock.
    constexpr int64_t BOUND = 1000;
    EXPECT_LT(worstClockError(0ns, {}), BOUND);

    // The FRMW reaches the tail through the redundancy copy only, carrying the reference time the master relays.
    net_->setLinkState(1, 2, false);
    runCycles(400);
    EXPECT_LT(worstClockError(0ns, {}), BOUND);
    runCycles(400);
    EXPECT_LT(worstClockError(0ns, {}), BOUND);
    EXPECT_TRUE(checkDCSync(*bus_, BOUND * 1ns));   // each slave against what it receives

    net_->setLinkState(1, 2, true);
    runCycles(400);
    EXPECT_LT(worstClockError(0ns, {}), BOUND);
}


TEST_F(DcRingTest, ring_broken_before_init_times_each_side_from_its_master_port)
{
    createRing(5);
    net_->setSendLatency(false, 1ms);   // both copies on the wire together (the redundancy one is routed 1 ms later)
    net_->setLinkState(2, 3, false);
    bus_->init();
    ASSERT_FALSE(link_->isRingClosed());
    bus_->enableDC(1ms, 0ns, 0ns);
    expectDelaysMatchRing({3, 4});

    slaves_[0]->setClockDrift(50.0);
    slaves_[4]->setClockDrift(-40.0);
    runCycles(800);
    EXPECT_LT(worstClockError(0ns, {}), 1000);
}


TEST_F(DcRingTest, split_ring_tail_follows_the_reference_clock_not_the_master_clock)
{
    slaves_[0]->setClockDrift(50.0);    // the reference runs away from the master clock
    bus_->init();
    bus_->enableDC(1ms, 0ns, 0ns);

    net_->setLinkState(0, 1, false);
    for (int i = 0; i < 400; ++i)
    {
        bus_->processDataWrite(noop);
    }

    auto tailToReference = [this](nanoseconds instant)
    {
        return (slaves_[2]->systemTimeAt(instant) - slaves_[0]->systemTimeAt(instant)).count();
    };
    nanoseconds const start = since_ecat_epoch();
    int64_t const before = tailToReference(start);
    for (int i = 0; i < 400; ++i)
    {
        bus_->processDataWrite(noop);
    }
    nanoseconds const end = since_ecat_epoch();

    // Seconds of mocked clock: a tail on the master clock would have drifted tens of us from the reference.
    ASSERT_GT(end - start, 1s);
    EXPECT_LT(abs(tailToReference(end) - before), 1000);
}


TEST_F(DcRingTest, failed_measurement_reopens_the_ring)
{
    createRing(5);
    auto nominal = std::make_shared<DropFilterSocket>(socket_nominal_);
    auto redundancy = std::make_shared<DropFilterSocket>(socket_redundancy_);
    relink(nominal, redundancy);
    bus_->init();

    // Every receive time read lost: the measurement fails with a port closed.
    for (auto filter : {nominal, redundancy})
    {
        filter->target_command = Command::FPRD;
        filter->target_offset = reg::DC_RECEIVED_TIME;
        filter->drop_remaining = -1;
    }
    EXPECT_THROW(bus_->enableDC(1ms, 0ns, 0ns), ErrorDatagram);
    EXPECT_TRUE(loopsOpen());

    for (auto filter : {nominal, redundancy})
    {
        filter->drop_remaining = 0;
    }
    uint16_t dl_status = 0;
    readRegister(*link_, busSlaveOf(0).address, reg::ESC_DL_STATUS, dl_status);
    EXPECT_TRUE(net_->ringIntact());
}


TEST_F(DcRingTest, lost_answer_to_the_port_close_still_reopens_it)
{
    createRing(5);
    auto redundancy = std::make_shared<ReplyDropSocket>(socket_redundancy_);
    relink(socket_nominal_, redundancy);
    bus_->init();

    // The close reaches the head through the nominal copy; the redundancy copy, behind it, already finds the head port
    // closed and loops back. Both come back on the redundancy port: lose them there.
    redundancy->target_command = Command::FPWR;
    redundancy->target_offset = reg::ESC_DL_CONTROL;
    redundancy->drop_remaining = 2;
    EXPECT_THROW(bus_->enableDC(1ms, 0ns, 0ns), ErrorDatagram);
    EXPECT_EQ(0, redundancy->drop_remaining);
    EXPECT_TRUE(loopsOpen());
}


TEST_F(DcRingTest, enable_dc_reopens_a_port_left_closed_by_an_aborted_measurement)
{
    createRing(5);
    auto nominal = std::make_shared<DropFilterSocket>(socket_nominal_);
    auto redundancy = std::make_shared<DropFilterSocket>(socket_redundancy_);
    relink(nominal, redundancy);
    bus_->init();

    // Every attempt to reopen the tail port lost: the measurement gives up with the port closed.
    for (auto filter : {nominal, redundancy})
    {
        filter->target_command = Command::FPWR;
        filter->target_offset = reg::ESC_DL_CONTROL;
        filter->skip_remaining = 3;
        filter->drop_remaining = -1;
    }
    EXPECT_THROW(bus_->enableDC(1ms, 0ns, 0ns), Error);
    EXPECT_FALSE(loopsOpen());

    for (auto filter : {nominal, redundancy})
    {
        filter->drop_remaining = 0;
    }
    bus_->enableDC(1ms, 0ns, 0ns);
    EXPECT_TRUE(loopsOpen());

    // Measured as the closed ring it is: a break is handled.
    net_->setLinkState(1, 2, false);
    runCycles(3);
    expectDelaysMatchRing({2, 3, 4});
}


TEST_F(DcRingTest, isolated_slave_is_skipped_and_the_break_handled_once)
{
    createRing(5);
    auto nominal = std::make_shared<CountingSocket>(socket_nominal_);
    relink(nominal, socket_redundancy_);
    bus_->init();
    bus_->enableDC(1ms, 0ns, 0ns);
    std::vector<int64_t> const nominal_delays = delayRegisters();

    // Node 2 powered off: both its links are gone, it answers no one. The copies count 4 slaves out of 5: no cut
    // fits, the delays come from the measurement of the broken ring, then the bus is left alone.
    net_->setLinkState(1, 2, false);
    net_->setLinkState(2, 3, false);
    runCycles(20);
    nominal->sent.clear();
    runCycles(100);
    EXPECT_EQ(0, nominal->count(Command::FPRD, reg::ESC_DL_STATUS));
    EXPECT_EQ(0, nominal->count(Command::FPRD, reg::DC_RECEIVED_TIME));
    EXPECT_EQ(0, nominal->count(Command::FPWR, reg::DC_SYSTEM_TIME_DELAY));
    expectDelaysMatchRing({3, 4}, 0, {2});

    net_->setLinkState(1, 2, true);
    net_->setLinkState(2, 3, true);
    runCycles(3);
    EXPECT_EQ(nominal_delays, delayRegisters());
}


TEST_F(DcRingTest, lost_delay_writes_are_retried_until_acknowledged)
{
    createRing(5);
    auto nominal = std::make_shared<DropFilterSocket>(socket_nominal_);
    auto redundancy = std::make_shared<DropFilterSocket>(socket_redundancy_);
    relink(nominal, redundancy);
    bus_->init();
    bus_->enableDC(1ms, 0ns, 0ns);
    std::vector<int64_t> const nominal_delays = delayRegisters();

    // The frame carrying the tail delays, then the one restoring them, lost on their way in.
    redundancy->target_command = Command::FPWR;
    redundancy->target_offset = reg::DC_SYSTEM_TIME_DELAY;
    redundancy->drop_remaining = 1;
    net_->setLinkState(1, 2, false);
    runCycles(5);
    EXPECT_EQ(0, redundancy->drop_remaining);
    expectDelaysMatchRing({2, 3, 4});

    nominal->target_command = Command::FPWR;
    nominal->target_offset = reg::DC_SYSTEM_TIME_DELAY;
    nominal->drop_remaining = 1;
    redundancy->drop_remaining = 1;
    net_->setLinkState(1, 2, true);
    runCycles(5);
    EXPECT_EQ(0, nominal->drop_remaining);
    EXPECT_EQ(nominal_delays, delayRegisters());
}


TEST_F(DcRingTest, break_handling_spreads_its_datagrams_over_cycles)
{
    createRing(60, 100ns);
    auto nominal = std::make_shared<CountingSocket>(socket_nominal_);
    relink(nominal, socket_redundancy_);
    bus_->init();
    bus_->enableDC(1ms, 0ns, 0ns);
    runCycles(2);

    // Ring datagrams of a cycle beside its FRMW: bounded, whatever the number of slaves.
    net_->setLinkState(29, 30, false);
    int most = 0;
    for (int cycle = 0; cycle < 30; ++cycle)
    {
        nominal->sent.clear();
        runCycles(1);
        int const ring = nominal->count(Command::FPRD, reg::ESC_DL_STATUS)
                       + nominal->count(Command::FPRD, reg::DC_RECEIVED_TIME)
                       + nominal->count(Command::BWR, reg::DC_RECEIVED_TIME)
                       + nominal->count(Command::BWR, reg::DC_RECEIVE_TIME_LATCH_MODE)
                       + nominal->count(Command::FPWR, reg::DC_RECEIVE_TIME_LATCH_MODE)
                       + nominal->count(Command::FPWR, reg::DC_SYSTEM_TIME_DELAY)
                       + nominal->count(Command::FPWR, reg::DC_SPEED_CNT_START);
        most = std::max(most, ring);
    }
    EXPECT_LE(most, MAX_ETHERCAT_DATAGRAMS);   // one frame at most
    std::vector<size_t> tail;
    for (size_t node = 30; node < 60; ++node)
    {
        tail.push_back(node);
    }
    expectDelaysMatchRing(tail);
}


TEST_F(DcRingTest, delay_rewrites_reset_the_time_loop_filters)
{
    createRing(5);
    auto redundancy = std::make_shared<CountingSocket>(socket_redundancy_);
    relink(socket_nominal_, redundancy);
    bus_->init();
    bus_->enableDC(1ms, 0ns, 0ns);

    // ESC datasheet sec. II 2.15.2.3: speed counter start is written after the system time delay changes, here in
    // the same write running from the delay up to it.
    redundancy->sent.clear();
    net_->setLinkState(1, 2, false);
    runCycles(5);
    EXPECT_GE(redundancy->count(Command::FPWR, reg::DC_SYSTEM_TIME_DELAY), 1);
    int const length = redundancy->longest[std::make_pair(Command::FPWR, reg::DC_SYSTEM_TIME_DELAY)];
    EXPECT_EQ(reg::DC_SPEED_CNT_START + 2 - reg::DC_SYSTEM_TIME_DELAY, length);
}


TEST_F(DcRingTest, reference_on_the_redundancy_side_of_the_break)
{
    createRing(5);
    disableDC(0);                       // reference clock on node 1
    slaves_[0]->setForwardingDelay(0ns);
    bus_->init();
    bus_->enableDC(1ms, 0ns, 0ns);

    // The head has no receive times to time the loop through a closed port 0: the precomputed delays are one
    // forwarding delay off (the emulator places that loop one forwarding delay late); the measurement of the broken
    // ring corrects them.
    net_->setLinkState(0, 1, false);
    runCycles(3);
    expectDelaysMatchRing({1, 2, 3, 4}, 1, {0}, 300);
    runCycles(10);
    expectDelaysMatchRing({1, 2, 3, 4}, 1, {0});
    slaves_[1]->setClockDrift(50.0);
    runCycles(400);
    EXPECT_LT(worstClockError(0ns, {}, 1, {0}), 1000);
}


TEST_F(DcRingTest, master_cable_cuts)
{
    createRing(5);
    bus_->init();
    bus_->enableDC(1ms, 0ns, 0ns);
    std::vector<int64_t> const nominal_delays = delayRegisters();

    // Head cable: every slave is fed by the redundancy port, the reference first through its closed port 0 loop, as
    // in the measurement from the redundancy port.
    net_->setMasterLinkState(false, false);
    runCycles(3);
    expectDelaysMatchRing({0, 1, 2, 3, 4});
    net_->setMasterLinkState(false, true);
    runCycles(3);
    EXPECT_EQ(nominal_delays, delayRegisters());

    // Tail cable: the ring opened where the measurement from the nominal port opened it.
    net_->setMasterLinkState(true, false);
    runCycles(3);
    EXPECT_EQ(nominal_delays, delayRegisters());
    expectDelaysMatchRing({});
}


TEST_F(DcRingTest, tail_delays_stay_positive)
{
    // J.p3 -> L (a branch ahead of the ring), J.p1 -> R -> C -> D, the ring closing on D.p1. J and L without DC: the
    // reference clock is R, behind the round trip through L.
    createRing(5);
    disableDC(0);
    disableDC(1);
    net_->connect(0, 3, 1, 0);
    net_->connect(0, 1, 2, 0);
    net_->connect(2, 1, 3, 0);
    net_->connect(3, 1, 4, 0);
    net_->setInjection(0, 0);
    net_->setSendLatency(false, 1ms);   // both copies on the wire together (the redundancy one is routed 1 ms later)
    bus_->init();
    bus_->enableDC(1ms, 0ns, 0ns);

    // D, fed by the redundancy port, sees the frame before the reference sees the nominal copy: a negative delay,
    // which ESC datasheet sec. II 2.15.2.3 gives no meaning to. The relayed time is taken earlier instead, by the
    // amount that brings the smallest delay of the redundancy side to zero.
    // With its port 0 closed J keeps two open ports and no receive times: the measurement from the redundancy port
    // misses the ring path and nothing is precomputed; the measurement of the broken ring gives the delays.
    net_->setLinkState(3, 4, false);
    runCycles(10);
    expectDelaysMatchRing({4}, 2, {0, 1, 4});
    EXPECT_EQ(0, delayRegister(4));
    runCycles(400);
    EXPECT_LT(worstClockError(0ns, {}, 2, {0, 1}), 1000);
}


TEST_F(DcRingTest, tail_delays_stay_positive_on_a_ring_broken_at_init)
{
    createRing(5);
    disableDC(0);
    disableDC(1);
    net_->connect(0, 3, 1, 0);
    net_->connect(0, 1, 2, 0);
    net_->connect(2, 1, 3, 0);
    net_->connect(3, 1, 4, 0);
    net_->setInjection(0, 0);
    net_->setSendLatency(false, 1ms);
    net_->setLinkState(3, 4, false);
    bus_->init();
    bus_->enableDC(1ms, 0ns, 0ns);

    // Measured as it is: D's passage from the redundancy port comes before the reference's from the nominal one.
    EXPECT_EQ(0, delayRegister(4));
    runCycles(400);
    EXPECT_LT(worstClockError(0ns, {}, 2, {0, 1}), 1000);
}


TEST_F(DcRingTest, large_closed_ring_is_measured)
{
    // Enough slaves that the delay writes travel in one burst right after the last loop change.
    createRing(60, 100ns);
    bus_->init();
    bus_->enableDC(1ms, 0ns, 0ns);
    EXPECT_EQ(5900ns, busSlaveOf(59).delay);
    EXPECT_TRUE(loopsOpen());
}


TEST_F(DcRingTest, tail_error_follows_the_send_skew_between_the_master_ports)
{
    createRing(5);
    net_->setSendLatency(false, 1ms);   // both copies on the wire together, as above
    bus_->init();
    bus_->enableDC(1ms, 0ns, 0ns);
    net_->setLinkState(1, 2, false);
    runCycles(400);

    auto tailError = [this]()
    {
        nanoseconds const instant = since_ecat_epoch();
        return (slaves_[3]->systemTimeAt(instant) - slaves_[0]->systemTimeAt(instant)).count();
    };

    // A constant skew between the two ports: the tail lags by that much, the master cannot see it.
    net_->setSendLatency(true, 2500ns);
    runCycles(10);
    EXPECT_EQ(-2500, tailError());

    // Send latency jitter on both ports, uniform over [0, 2 us): the relay carries it into the tail sample by sample
    // (the emulated time loop applies each difference up to 4 us at once, a real ESC filters it).
    constexpr int64_t JITTER = 2000;
    uint64_t rng = 0x9E3779B97F4A7C15ull;
    auto draw = [&rng]()
    {
        rng ^= rng << 13;
        rng ^= rng >> 7;
        rng ^= rng << 17;
        return nanoseconds(static_cast<int64_t>(rng % JITTER));
    };
    int64_t worst = 0;
    double squares = 0;
    constexpr int SAMPLES = 1000;
    for (int cycle = 0; cycle < 2 * SAMPLES; ++cycle)
    {
        net_->setSendLatency(false, 1ms + draw());
        net_->setSendLatency(true, draw());
        runCycles(1);
        if (cycle >= SAMPLES)
        {
            int64_t const error = tailError();
            worst = std::max(worst, static_cast<int64_t>(abs(error)));
            squares += static_cast<double>(error) * static_cast<double>(error);
        }
    }
    EXPECT_LT(worst, JITTER);
    EXPECT_LT(std::sqrt(squares / SAMPLES), JITTER / 2.0);  // difference of two uniform latencies: JITTER / sqrt(6)
}


TEST_F(DcRingTest, lost_final_reopen_is_retried)
{
    createRing(5);
    auto nominal = std::make_shared<DropFilterSocket>(socket_nominal_);
    auto redundancy = std::make_shared<DropFilterSocket>(socket_redundancy_);
    relink(nominal, redundancy);
    bus_->init();

    // DL control writes: head close, head reopen, tail close, tail reopen. Lose the tail reopen once on both ports.
    for (auto filter : {nominal, redundancy})
    {
        filter->target_command = Command::FPWR;
        filter->target_offset = reg::ESC_DL_CONTROL;
        filter->skip_remaining = 3;
        filter->drop_remaining = 1;
    }
    EXPECT_NO_THROW(bus_->enableDC(1ms, 0ns, 0ns));
    EXPECT_EQ(0, nominal->drop_remaining);
    EXPECT_TRUE(loopsOpen());
}


TEST_F(DcRingTest, frmw_answer_without_the_reference_is_no_reference_reading)
{
    createRing(5);
    auto nominal = std::make_shared<DropFilterSocket>(socket_nominal_);
    link_ = std::make_shared<Link>(nominal, socket_redundancy_, [](){});
    auto probe = std::make_unique<ProbeBus>(link_);
    ProbeBus& bus = *probe;
    bus_ = std::move(probe);
    bus_->configureWaitLatency(0ns, 0ns);
    slaves_[0]->setClockDrift(50.0);    // an exactly predicted reference reads as an echo: one sample coasted
    bus_->init();
    bus_->enableDC(1ms, 0ns, 0ns);
    net_->setLinkState(1, 2, false);
    runCycles(5);
    EXPECT_TRUE(bus.referenceCaptured());

    // The copy through the reference lost: only the tail's copy returns, written by slaves that did not read.
    nominal->target_command = Command::FRMW;
    nominal->target_offset = reg::DC_SYSTEM_TIME;
    nominal->drop_remaining = 1;
    runCycles(1);
    EXPECT_EQ(0, nominal->drop_remaining);
    EXPECT_FALSE(bus.referenceCaptured());
}


TEST_F(DcRingTest, lost_dl_status_answer_is_read_again)
{
    createRing(5);
    auto redundancy = std::make_shared<DropFilterSocket>(socket_redundancy_);
    relink(socket_nominal_, redundancy);
    bus_->init();
    bus_->enableDC(1ms, 0ns, 0ns);

    // The DL status reads reach the tail through the redundancy copy: losing it leaves only the nominal copy, which
    // missed the tail slaves rather than found them cut off.
    redundancy->target_command = Command::FPRD;
    redundancy->target_offset = reg::ESC_DL_STATUS;
    redundancy->drop_remaining = 1;
    net_->setLinkState(1, 2, false);
    runCycles(10);
    EXPECT_EQ(0, redundancy->drop_remaining);
    expectDelaysMatchRing({2, 3, 4});
}


TEST_F(DcRingTest, unacknowledged_break_delay_is_restored_on_heal)
{
    createRing(5);
    auto redundancy = std::make_shared<ReplyDropSocket>(socket_redundancy_);
    relink(socket_nominal_, redundancy);
    bus_->init();
    bus_->enableDC(1ms, 0ns, 0ns);
    std::vector<int64_t> const nominal_delays = delayRegisters();

    // The tail delays reach the slaves but none of their answers comes back before the ring heals.
    redundancy->target_command = Command::FPWR;
    redundancy->target_offset = reg::DC_SYSTEM_TIME_DELAY;
    redundancy->drop_remaining = -1;
    net_->setLinkState(1, 2, false);
    runCycles(3);
    ASSERT_NE(nominal_delays, delayRegisters());

    // The master sees the heal one cycle late: answers lost up to then too.
    net_->setLinkState(1, 2, true);
    runCycles(1);
    redundancy->drop_remaining = 0;
    runCycles(3);
    EXPECT_EQ(nominal_delays, delayRegisters());
}


TEST_F(DcRingTest, delay_writes_to_a_slave_lost_after_the_locate_slow_down)
{
    createRing(5);
    auto nominal = std::make_shared<CountingSocket>(socket_nominal_);
    relink(nominal, socket_redundancy_);
    bus_->init();
    bus_->enableDC(1ms, 0ns, 0ns);

    // Node 2 goes away before acknowledging its new delay.
    net_->setLinkState(1, 2, false);
    runCycles(2);
    net_->setLinkState(2, 3, false);
    net_->setLinkState(3, 4, false);
    runCycles(20);
    nominal->sent.clear();
    runCycles(1000);
    EXPECT_LE(nominal->count(Command::FPWR, reg::DC_SYSTEM_TIME_DELAY), 1000 / 64 + 1);
}


TEST_F(DcRingTest, break_handling_leaves_room_for_the_cyclic_datagrams)
{
    createRing(5);
    bus_->init();
    bus_->enableDC(1ms, 0ns, 0ns);
    net_->setLinkState(1, 2, false);

    // An application frame nearly fills the datagrams in flight: the drift FRMW still goes, break handling waits.
    for (int cycle = 0; cycle < 5; ++cycle)
    {
        for (int i = 0; i < 250; ++i)
        {
            link_->addDatagram(Command::NOP, 0, nullptr, 1,
                               [](DatagramHeader const*, uint8_t const*, uint16_t) { return DatagramState::OK; },
                               [](DatagramState const&) {});
        }
        EXPECT_NO_THROW(bus_->processDataWrite(noop));
    }
    runCycles(3);
    expectDelaysMatchRing({2, 3, 4});
}


TEST_F(DcRingTest, break_moving_without_closing_the_ring_is_located_again)
{
    createRing(5);
    bus_->init();
    bus_->enableDC(1ms, 0ns, 0ns);
    net_->setLinkState(1, 2, false);
    runCycles(5);
    expectDelaysMatchRing({2, 3, 4});

    // Second fault, then the first one repaired: the ring never closes in between.
    net_->setLinkState(3, 4, false);
    runCycles(5);
    net_->setLinkState(1, 2, true);
    runCycles(5);
    expectDelaysMatchRing({4});
}


TEST_F(DcRingTest, break_timeline)
{
    for (size_t n : {5, 50})
    {
        createRing(n, 100ns);
        auto nominal = std::make_shared<CountingSocket>(socket_nominal_);
        relink(nominal, socket_redundancy_);
        bus_->init();
        bus_->enableDC(1ms, 0ns, 0ns);
        runCycles(2);

        // Cycle 1 brings the working counters of the broken ring back, cycles 2 and 3 write the precomputed delays
        // (one frame of break handling per cycle: 15 slaves).
        std::vector<size_t> tail;
        for (size_t node = n / 2; node < n; ++node)
        {
            tail.push_back(node);
        }
        net_->setLinkState(n / 2 - 1, n / 2, false);
        runCycles(3);
        expectDelaysMatchRing(tail);

        // Then the broken ring is measured; it agrees here, and the bus is left alone once done.
        runCycles(20);
        nominal->sent.clear();
        runCycles(10);
        EXPECT_TRUE(nominal->sent.size() <= 1) << "n " << n;    // the FRMW only
        expectDelaysMatchRing(tail);
    }
}


TEST_F(DcRingTest, lost_frmw_copy_on_a_broken_ring_changes_nothing)
{
    createRing(5);
    auto nominal = std::make_shared<CountingSocket>(socket_nominal_);
    auto redundancy = std::make_shared<DropFilterSocket>(socket_redundancy_);
    relink(nominal, redundancy);
    bus_->init();
    bus_->enableDC(1ms, 0ns, 0ns);
    net_->setLinkState(1, 2, false);
    runCycles(20);

    // One copy lost: its working counter is missing from the split for one cycle.
    redundancy->target_command = Command::FRMW;
    redundancy->target_offset = reg::DC_SYSTEM_TIME;
    redundancy->drop_remaining = 1;
    nominal->sent.clear();
    runCycles(10);
    EXPECT_EQ(0, redundancy->drop_remaining);
    EXPECT_TRUE(nominal->sent.size() <= 1);     // the FRMW only
    expectDelaysMatchRing({2, 3, 4});
}


TEST_F(DcRingTest, break_moving_onto_the_nominal_cable)
{
    createRing(5);
    bus_->init();
    bus_->enableDC(1ms, 0ns, 0ns);
    net_->setLinkState(1, 2, false);
    runCycles(20);

    // The nominal cable goes, then the first break is repaired: everything is fed by the redundancy port.
    net_->setMasterLinkState(false, false);
    runCycles(2);
    net_->setLinkState(1, 2, true);
    runCycles(20);
    expectDelaysMatchRing({0, 1, 2, 3, 4});
}


TEST_F(DcRingTest, enable_dc_survives_a_port_left_closed_on_a_slave_now_gone)
{
    createRing(5);
    auto nominal = std::make_shared<DropFilterSocket>(socket_nominal_);
    auto redundancy = std::make_shared<DropFilterSocket>(socket_redundancy_);
    relink(nominal, redundancy);
    bus_->init();
    for (auto filter : {nominal, redundancy})
    {
        filter->target_command = Command::FPWR;
        filter->target_offset = reg::ESC_DL_CONTROL;
        filter->skip_remaining = 3;
        filter->drop_remaining = -1;
    }
    EXPECT_THROW(bus_->enableDC(1ms, 0ns, 0ns), Error);

    // The slave whose port stayed closed is gone when the bus is brought up again.
    for (auto filter : {nominal, redundancy})
    {
        filter->drop_remaining = 0;
    }
    net_->setLinkState(3, 4, false);
    net_->setMasterLinkState(true, false);
    bus_->init();
    ASSERT_EQ(4u, bus_->slaves().size());
    EXPECT_NO_THROW(bus_->enableDC(1ms, 0ns, 0ns));
}


TEST_F(DcRingTest, relayed_time_moves_once_the_delays_are_acknowledged)
{
    // Same bus as tail_delays_stay_positive: D's delay is raised by 600 ns, the relayed time taken 600 ns earlier.
    createRing(5);
    disableDC(0);
    disableDC(1);
    net_->connect(0, 3, 1, 0);
    net_->connect(0, 1, 2, 0);
    net_->connect(2, 1, 3, 0);
    net_->connect(3, 1, 4, 0);
    net_->setInjection(0, 0);
    auto redundancy = std::make_shared<ReplyDropSocket>(socket_redundancy_);
    link_ = std::make_shared<Link>(socket_nominal_, redundancy, [](){});
    auto probe = std::make_unique<ProbeBus>(link_);
    ProbeBus& bus = *probe;
    bus_ = std::move(probe);
    bus_->configureWaitLatency(0ns, 0ns);
    bus_->init();
    bus_->enableDC(1ms, 0ns, 0ns);

    redundancy->target_command = Command::FPWR;
    redundancy->target_offset = reg::DC_SYSTEM_TIME_DELAY;
    redundancy->drop_remaining = -1;
    net_->setLinkState(3, 4, false);
    runCycles(10);
    EXPECT_EQ(0, delayRegister(4));         // written...
    EXPECT_EQ(0ns, bus.prefillShift());     // ...but not acknowledged

    redundancy->drop_remaining = 0;
    runCycles(3);
    EXPECT_EQ(600ns, bus.prefillShift());
}


TEST_F(DcRingTest, slave_without_dc_on_the_ring_is_measured_as_wire)
{
    createRing(5);
    disableDC(2);
    bus_->init();
    uint16_t const station = busSlaveOf(2).address;
    auto nominal = std::make_shared<NoReceiveTimesSocket>(socket_nominal_, station);
    auto redundancy = std::make_shared<NoReceiveTimesSocket>(socket_redundancy_, station);
    link_ = std::make_shared<Link>(nominal, redundancy, [](){});
    bus_ = std::make_unique<Bus>(link_);
    bus_->configureWaitLatency(0ns, 0ns);
    bus_->init();
    bus_->enableDC(1ms, 0ns, 0ns);

    // The broken ring is measured once: node 2's empty answer is no reason to read it again.
    nominal->reads = 0;
    redundancy->reads = 0;
    net_->setLinkState(3, 4, false);
    runCycles(12);
    EXPECT_EQ(1, nominal->reads);
    EXPECT_EQ(1, redundancy->reads);
    expectDelaysMatchRing({4}, 0, {2});
}


TEST_F(DcRingTest, each_frmw_answer_is_checked_against_its_own_payload)
{
    createRing(5);
    slaves_[0]->setClockDrift(50.0);
    auto nominal = std::make_shared<DropFilterSocket>(socket_nominal_);
    link_ = std::make_shared<Link>(nominal, socket_redundancy_, [](){});
    auto probe = std::make_unique<ProbeBus>(link_);
    ProbeBus& bus = *probe;
    bus_ = std::move(probe);
    bus_->configureWaitLatency(0ns, 0ns);
    bus_->init();
    bus_->enableDC(1ms, 0ns, 0ns);
    net_->setLinkState(1, 2, false);
    runCycles(20);

    // Two FRMW in flight (one frame), the copy through the reference lost: only payload echoes come back.
    nominal->target_command = Command::FRMW;
    nominal->target_offset = reg::DC_SYSTEM_TIME;
    nominal->drop_remaining = 1;
    uint64_t const relayed = bus.relayedReference();
    bus_->sendDriftCompensation(noop);
    bus_->sendDriftCompensation(noop);
    link_->processDatagrams();
    EXPECT_EQ(0, nominal->drop_remaining);
    EXPECT_EQ(relayed, bus.relayedReference());
    EXPECT_FALSE(bus.referenceCaptured());
}


TEST_F(DcRingTest, break_handling_progresses_with_a_single_free_datagram_slot)
{
    createRing(5);
    bus_->init();
    bus_->enableDC(1ms, 0ns, 0ns);
    net_->setLinkState(1, 2, false);

    // The application keeps all but one datagram slot busy: break handling sends one datagram per cycle.
    for (int cycle = 0; cycle < 60; ++cycle)
    {
        for (int i = 0; i < 253; ++i)
        {
            link_->addDatagram(Command::NOP, 0, nullptr, 1, acknowledge, ignore);
        }
        bus_->processDataWrite(noop);
    }
    expectDelaysMatchRing({2, 3, 4});
}


TEST_F(DcRingTest, heal_keeps_restoring_the_delays_until_the_slaves_take_them)
{
    createRing(5);
    auto nominal = std::make_shared<DropFilterSocket>(socket_nominal_);
    relink(nominal, socket_redundancy_);
    bus_->init();
    bus_->enableDC(1ms, 0ns, 0ns);
    std::vector<int64_t> const nominal_delays = delayRegisters();
    net_->setLinkState(1, 2, false);
    runCycles(20);
    ASSERT_NE(nominal_delays, delayRegisters());

    // Every restoring write lost for a while, well past the attempts made at full rate.
    nominal->target_command = Command::FPWR;
    nominal->target_offset = reg::DC_SYSTEM_TIME_DELAY;
    nominal->drop_remaining = -1;
    net_->setLinkState(1, 2, true);
    runCycles(30);
    nominal->drop_remaining = 0;
    runCycles(70);
    EXPECT_EQ(nominal_delays, delayRegisters());
}


TEST_F(DcRingTest, latch_missed_by_a_side_of_the_break_is_sent_again)
{
    createRing(5);
    auto redundancy = std::make_shared<DropFilterSocket>(socket_redundancy_);
    relink(socket_nominal_, redundancy);
    bus_->init();
    bus_->enableDC(1ms, 0ns, 0ns);

    // The copy of the latch for the redundancy side lost: those slaves keep the receive times of an older latch.
    redundancy->target_command = Command::BWR;
    redundancy->target_offset = reg::DC_RECEIVED_TIME;
    redundancy->drop_remaining = 1;
    net_->setLinkState(2, 3, false);
    runCycles(20);
    EXPECT_EQ(0, redundancy->drop_remaining);
    expectDelaysMatchRing({3, 4});
}


TEST_F(DcRingTest, lost_latch_mode_write_is_sent_again)
{
    createRing(5);
    auto nominal_drop = std::make_shared<DropFilterSocket>(socket_nominal_);
    auto redundancy_drop = std::make_shared<DropFilterSocket>(socket_redundancy_);
    auto nominal = std::make_shared<CountingSocket>(nominal_drop);
    relink(nominal, redundancy_drop);
    bus_->init();
    bus_->enableDC(1ms, 0ns, 0ns);

    for (auto filter : {nominal_drop, redundancy_drop})
    {
        filter->target_command = Command::BWR;
        filter->target_offset = reg::DC_RECEIVE_TIME_LATCH_MODE;
        filter->drop_remaining = 1;
    }
    nominal->sent.clear();
    net_->setLinkState(2, 3, false);
    runCycles(20);
    EXPECT_EQ(2, nominal->count(Command::BWR, reg::DC_RECEIVE_TIME_LATCH_MODE));
    expectDelaysMatchRing({3, 4});
}


TEST_F(DcRingTest, ring_broken_at_init_heals_and_breaks_again)
{
    // Same bus as tail_delays_stay_positive_on_a_ring_broken_at_init: the relayed time is shifted by 600 ns.
    createRing(5);
    disableDC(0);
    disableDC(1);
    net_->connect(0, 3, 1, 0);
    net_->connect(0, 1, 2, 0);
    net_->connect(2, 1, 3, 0);
    net_->connect(3, 1, 4, 0);
    net_->setInjection(0, 0);
    net_->setSendLatency(false, 1ms);   // both copies on the wire together (the redundancy one is routed 1 ms later)
    net_->setLinkState(3, 4, false);
    link_ = std::make_shared<Link>(socket_nominal_, socket_redundancy_, [](){});
    auto probe = std::make_unique<ProbeBus>(link_);
    ProbeBus& bus = *probe;
    bus_ = std::move(probe);
    bus_->configureWaitLatency(0ns, 0ns);
    bus_->init();
    bus_->enableDC(1ms, 0ns, 0ns);
    runCycles(20);
    ASSERT_EQ(600ns, bus.prefillShift());

    // Healed: nothing reads the relayed time any more. The closed ring was never measured: its delays stay.
    net_->setLinkState(3, 4, true);
    runCycles(5);
    EXPECT_EQ(0ns, bus.prefillShift());

    // A break elsewhere is still measured, and the slaves cut from the reference follow it.
    net_->setLinkState(2, 3, false);
    runCycles(20);
    EXPECT_EQ(0, std::min(delayRegister(3), delayRegister(4)));
    runCycles(400);
    EXPECT_LT(worstClockError(0ns, {}, 2, {0, 1}), 1000);
}
