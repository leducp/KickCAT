// Distributed Clocks end-to-end tests: a real master Bus driving emulated slaves
// whose local clocks (drift injection, time control loop) derive from the mocked
// clock, so propagation delay measurement, offset compensation and drift
// convergence are fully deterministic.
#include <gtest/gtest.h>

#include <array>
#include <memory>
#include <vector>

#include "mocks/EmulatedNetworkHelpers.h"
#include "mocks/Time.h"

#include "kickcat/Bus.h"
#include "kickcat/Link.h"
#include "kickcat/LoopbackSocket.h"
#include "kickcat/SocketNull.h"

using namespace kickcat;

namespace
{
    // The 0x0910 view of an ESC at one instant, read as a frame passing it then would.
    nanoseconds systemTimeAt(EmulatedESC& esc, nanoseconds instant)
    {
        uint64_t time = 0;
        DatagramHeader header{Command::APRD, 0, createAddress(0, reg::DC_SYSTEM_TIME), sizeof(time), 0, 0, 0, 0};
        uint16_t wkc = 0;
        esc.setProcessingTime(instant);
        esc.processDatagram(&header, &time, &wkc);
        esc.setProcessingTime(nanoseconds::max());
        EXPECT_EQ(1, wkc);
        return nanoseconds(time);
    }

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
            resetMockClock();
            slaves_ = makeSlaves(3);
            for (auto& s : slaves_)
            {
                s->loadEeprom(minimalEeprom());
            }
            net_ = std::make_unique<EmulatedNetwork>(pointers(slaves_));
            net_->setRedundancyInjection(2, 1); // close the ring on the tail slave

            socket_nominal_    = std::make_shared<PhysicalSocket>(*net_, NIC::NOMINAL);
            socket_redundancy_ = std::make_shared<PhysicalSocket>(*net_, NIC::REDUNDANCY);
            socket_nominal_->setPeer(socket_redundancy_.get());
            socket_redundancy_->setPeer(socket_nominal_.get());
            link_ = std::make_shared<Link>(socket_nominal_, socket_redundancy_, [](){});
            bus_ = std::make_unique<Bus>(link_);
            bus_->configureWaitLatency(0ns, 0ns);
        }

        std::vector<std::unique_ptr<EmulatedESC>> slaves_;
        std::unique_ptr<EmulatedNetwork> net_;
        std::shared_ptr<PhysicalSocket> socket_nominal_;
        std::shared_ptr<PhysicalSocket> socket_redundancy_;
        std::shared_ptr<Link> link_;
        std::unique_ptr<Bus> bus_;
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


TEST_F(DcBusTest, init_bus_with_several_frames_in_flight)
{
    // Enough slaves for Link to split a broadcast phase over several frames before reading.
    createSlaves(40, 100ns);
    initBus();

    EXPECT_EQ(40u, bus_->slaves().size());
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
    createSlaves(4, 1us);       // delays well beyond the tolerance below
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
    nanoseconds const reference = systemTimeAt(*slaves_[0], instant);
    for (size_t i = 1; i < slaves_.size(); ++i)
    {
        EXPECT_LT(abs((systemTimeAt(*slaves_[i], instant) - reference).count()), 1000) << "slave " << i;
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


TEST_F(DcRingTest, split_ring_tail_segment_keeps_tracking_master_time)
{
    // Drifting tail slaves: after the split they are cut from the reference clock
    // (slave 0) and only see the FRMW copy injected on the redundancy NIC. The
    // FRMW prefill (master time) must keep them disciplined to the master clock
    // instead of slamming their system time toward zero.
    slaves_[1]->setClockDrift(80.0);
    slaves_[2]->setClockDrift(-120.0);

    bus_->init();
    bus_->enableDC(1ms, 0ns, 0ns);
    EXPECT_TRUE(checkDCSync(*bus_, 10us));

    net_->setLinkState(0, 1, false);
    ASSERT_FALSE(net_->ringIntact());

    // The switch from reference-slave time to master prefill time is a millisecond
    // scale step under the mocked clock (1ms per now() call); the loop
    // slews it away at the speed-counter-start bound (~4us per cycle).
    for (int i = 0; i < 400; ++i)
    {
        bus_->processDataWrite(noop);
    }

    nanoseconds const master_now = since_ecat_epoch();
    for (size_t i = 1; i < slaves_.size(); ++i)
    {
        // Still on master time (a zero payload would leave an offset of ~26 years
        // of ecat epoch, and a saturated 0x92C of ~2.1s).
        EXPECT_LT(abs((slaves_[i]->localSystemTime() - master_now).count()),
                  duration_cast<nanoseconds>(20ms).count()) << "slave " << i;
        EXPECT_LT(diffMagnitude(timeDiffRaw(*slaves_[i])), 10000u) << "slave " << i;
    }

    // The master-side view agrees: both frame copies are routed each cycle and the
    // tail slaves still report synchronized.
    EXPECT_TRUE(checkDCSync(*bus_, 10us));
}


TEST_F(DcRingTest, delays_of_a_closed_ring_are_measured_with_its_tail_open)
{
    for (auto& slave : slaves_)
    {
        slave->setForwardingDelay(100ns);
    }
    bus_->init();
    bus_->enableDC(1ms, 0ns, 0ns);

    auto& slaves = bus_->slaves();
    EXPECT_EQ(0ns,   slaves[0].delay);
    EXPECT_EQ(100ns, slaves[1].delay);
    EXPECT_EQ(200ns, slaves[2].delay);

    // The tail port is open again: the ring stays closed.
    uint16_t control = 0;
    slaves_[2]->read(reg::ESC_DL_CONTROL, &control, sizeof(control));
    EXPECT_EQ(0, control & 0xFF00);
    bus_->processDataWrite(noop);
    EXPECT_TRUE(link_->isRingClosed());
}


TEST_F(DcRingTest, slaves_behind_a_ring_broken_at_initialization_keep_a_delay_of_0)
{
    for (auto& slave : slaves_)
    {
        slave->setForwardingDelay(100ns);
    }
    net_->setLinkState(1, 2, false);
    bus_->init();
    bus_->enableDC(1ms, 0ns, 0ns);

    std::array<uint32_t, 3> delays{};
    for (size_t node = 0; node < slaves_.size(); ++node)
    {
        slaves_[node]->read(reg::DC_SYSTEM_TIME_DELAY, &delays[node], sizeof(uint32_t));
    }
    EXPECT_EQ((std::array<uint32_t, 3>{0, 100, 0}), delays);
}


TEST(DcWiringTest, enable_dc_rejects_a_slave_entered_through_another_port_than_0)
{
    for (size_t reversed : {1, 2})  // in the middle of the line, then at its end
    {
        SCOPED_TRACE(reversed);
        resetMockClock();
        auto escs = makeSlaves(3);
        for (auto& esc : escs)
        {
            esc->loadEeprom(minimalEeprom());
        }
        EmulatedNetwork net(pointers(escs));
        uint8_t exit_port = 1;
        for (size_t node = 1; node < escs.size(); ++node)
        {
            uint8_t entry_port = 0;
            if (node == reversed)
            {
                entry_port = 1;
            }
            net.connect(node - 1, exit_port, node, entry_port);
            exit_port = static_cast<uint8_t>(1 - entry_port);
        }
        net.setInjection(0, 0);

        auto socket = std::make_shared<PhysicalSocket>(net, NIC::NOMINAL);
        auto link = std::make_shared<Link>(socket, std::make_shared<SocketNull>(), [](){});
        Bus bus(link);
        bus.configureWaitLatency(0ns, 0ns);
        bus.init();
        EXPECT_THROW(bus.enableDC(1ms, 0ns, 0ns), Error);
    }
}


TEST_F(DcRingTest, slaves_behind_a_ring_broken_after_init_keep_a_delay_of_0)
{
    for (auto& slave : slaves_)
    {
        slave->setForwardingDelay(100ns);
    }
    bus_->init();
    net_->setLinkState(1, 2, false);
    bus_->enableDC(1ms, 0ns, 0ns);

    std::array<uint32_t, 3> delays{};
    for (size_t node = 0; node < slaves_.size(); ++node)
    {
        slaves_[node]->read(reg::DC_SYSTEM_TIME_DELAY, &delays[node], sizeof(uint32_t));
    }
    EXPECT_EQ((std::array<uint32_t, 3>{0, 100, 0}), delays);
}


// A.p3 -> B, B.p1 -> redundancy NIC, A.p1 -> C: C is processed after the ring returns, so the tail found from the scan
// is A.p1, not B.p1.
TEST_F(DcRingTest, enable_dc_reports_a_ring_it_cannot_open_at_its_tail)
{
    net_->connect(0, 3, 1, 0);
    net_->connect(0, 1, 2, 0);
    net_->setRedundancyInjection(1, 1);
    bus_->init();
    EXPECT_THROW(bus_->enableDC(1ms, 0ns, 0ns), Error);

    uint16_t control = 0;
    slaves_[0]->read(reg::ESC_DL_CONTROL, &control, sizeof(control));
    EXPECT_EQ(0, control & 0xFF00);
}
