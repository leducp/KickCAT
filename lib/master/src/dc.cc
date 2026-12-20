#include <inttypes.h>
#include <algorithm>
#include <string>
#include <system_error>
#include <type_traits>
#include <unordered_map>

#include "Bus.h"
#include "debug.h"
#include "Diagnostics.h"
#include "helpers.h"
#include "kickcat/OS/Timer.h"

namespace kickcat
{
    namespace
    {
        enum class RingError
        {
            NOT_CLOSED = 1,     // the frames do not come back through the redundancy port
            NO_SINGLE_OPENING,  // the bus tree of the ring has no single port pair to open it
        };

        class RingErrorCategory : public std::error_category
        {
        public:
            char const* name() const noexcept override
            {
                return "kickcat.ring";
            }

            std::string message(int ev) const override
            {
                switch (static_cast<RingError>(ev))
                {
                    case RingError::NOT_CLOSED:        { return "not a closed redundancy ring"; }
                    case RingError::NO_SINGLE_OPENING: { return "no single port pair opens the ring"; }
                }
                return "unknown ring error";
            }
        };

        std::error_code make_error_code(RingError e)
        {
            static RingErrorCategory category;
            return {static_cast<int>(e), category};
        }
    }
}

template<>
struct std::is_error_code_enum<kickcat::RingError> : std::true_type
{ };

namespace kickcat
{
    namespace
    {
        constexpr uint16_t TEMPORARY_LOOP = 1 << 1;    // ESC DL control 0x0100[1]

        // A slave fed by the other master port than the reference may pass the frame before the reference does: its
        // delay would be negative, which the ESC datasheet gives no meaning to (sec. II 2.15.2.3). The relayed time,
        // which only those slaves read, is taken earlier by the amount that brings their smallest delay to zero.
        nanoseconds shiftRelayedDelays(std::vector<nanoseconds>& delays, std::vector<bool> const& relayed)
        {
            nanoseconds smallest{0};
            for (std::size_t i = 0; i < relayed.size(); ++i)
            {
                if (relayed[i])
                {
                    smallest = std::min(smallest, delays[i]);
                }
            }
            for (std::size_t i = 0; i < relayed.size(); ++i)
            {
                if (relayed[i])
                {
                    delays[i] -= smallest;
                }
            }
            return -smallest;
        }
    }


    void Bus::sync(Timer& timer) const
    {
        if (last_ref_time_valid_)
        {
            timer.sync_to(last_ref_system_time_);

            // Consume it: a lost cyclic FRMW leaves this false, so a frame-less cycle coasts
            // rather than re-feed a frozen value (which would wind the integrator through the outage).
            last_ref_time_valid_ = false;
        }
        else
        {
            timer.coast();
        }
    }


    nanoseconds Bus::enableDC(nanoseconds cycle_time, nanoseconds shift_cycle, nanoseconds start_delay)
    {
        for (auto& slave : slaves_)
        {
            if (slave.esc.features & ESC::feature::DC_AVAILABLE)
            {
                dc_slave_ = &slave;
                break;
            }
        }
        if (dc_slave_ == nullptr)
        {
            THROW_ERROR("No dc slave found");
        }
        dc_info("DC reference slave is %d\n", dc_slave_->address);
        relay_valid_ = false;

        //-------- Apply propagation delay and system time offset -------//
        dc_prefill_shift_ = 0ns;

        // A previous measurement that could not reopen its port left the ring looking broken.
        if (dc_port_left_closed_)
        {
            dc_port_left_closed_ = false;
            try
            {
                writeRegister(*link_, dc_left_closed_address_, reg::ESC_DL_CONTROL, dc_left_closed_control_);
                uint16_t status = 0;
                readRegister(*link_, dc_left_closed_address_, reg::ESC_DL_STATUS, status);
                fetchDL();
            }
            catch (ErrorDatagram const&)
            {
                dc_error("Slave %d: port left closed by a DC measurement could not be reopened\n", dc_left_closed_address_);
            }
        }

        auto const ring = findRingPorts();
        if ((not ring) and (ring.error() == RingError::NO_SINGLE_OPENING))
        {
            dc_warning("Redundancy ring without a single port pair to open it: propagation delays measured on the closed ring\n");
        }

        // Trigger latch time on received registers whenever the frame pass by the port 0-3.
        // Master time is sampled before sending the latch frame: the offsets are computed
        // against the latched receive times, sampling after the round trip would inflate
        // every offset by one full round trip.
        nanoseconds now = since_ecat_epoch();
        if (ring)
        {
            // Ring opened at the tail: a line from the nominal port.
            fetchReceivedTimesWithPortClosed(slaves_[ring->tail], ring->tail_port);
        }
        else
        {
            fetchReceivedTimes();
        }
        computePropagationDelay(now);
        if (ring)
        {
            fetchDL(); // the delays were computed on the opened ring, the bus runs on the closed one
        }
        applyMasterTime();

        //------------------ Static drift compensation ------------------//
        // 1. set filter depths, then reset the time control loop
        //    - System Time Diff filter depth (0x0934) = 0x00 (no filtering on diff)
        //    - Speed Counter filter depth (0x0935)    = 0x0c (12 -> 2^12 IIR averaging)
        //    A higher speed counter filter depth damps the PLL, preventing oscillation
        //    when the initial system time difference is large (e.g. branch 2 in Y-topology).
        //    Depths are written first: on several ESCs a depth change only takes effect
        //    once the speed counter start (0x0930) is rewritten, which resets the filters.
        uint16_t filter_settings = 0x0c00;
        broadcastWrite(reg::DC_TIME_FILTER, &filter_settings, sizeof(filter_settings));
        uint16_t reset = 0x1000;
        broadcastWrite(reg::DC_SPEED_CNT_START, &reset, sizeof(uint16_t));

        // 2. Send multiple FRMW drift compensation frames (15000 from the doc)
        auto error = [](DatagramState const& state)
        {
            THROW_ERROR_DATAGRAM("Error while doing static drift compensation", state);
        };

        for (int i = 0; i < 15000; ++i)
        {
            sendDriftCompensation(error);
            link_->processDatagrams();
        }

        //----------------------- Apply cycle time ----------------------//
        uint32_t cycle_time_raw = static_cast<uint32_t>(cycle_time.count());
        broadcastWrite(reg::DC_SYNC0_CYCLE_TIME, &cycle_time_raw, 4);

        //------------------------ Set start time -----------------------//
        // 1. Get current network time to compute start time (relative to absolute)
        uint64_t network_time = 0;
        bool network_time_acquired = false;
        auto process = [&network_time, &network_time_acquired](DatagramHeader const*, uint8_t const* data, uint16_t wkc)
        {
            if (wkc != 1)
            {
                return DatagramState::INVALID_WKC;
            }

            std::memcpy(&network_time, data, 8);
            network_time_acquired = true;
            return DatagramState::OK;
        };

        // A lost frame here would silently yield a bogus SYNC0 start time: retry a
        // bounded number of times before giving up loudly.
        DatagramState last_state = DatagramState::LOST;
        auto network_time_error = [&last_state](DatagramState const& state)
        {
            last_state = state;
        };

        constexpr int NETWORK_TIME_READ_ATTEMPTS = 3;
        for (int attempt = 0; (attempt < NETWORK_TIME_READ_ATTEMPTS) and (not network_time_acquired); ++attempt)
        {
            link_->addDatagram(Command::FPRD, createAddress(dc_slave_->address, reg::DC_SYSTEM_TIME), nullptr, 8, process, network_time_error);
            link_->processDatagrams();
        }
        if (not network_time_acquired)
        {
            THROW_ERROR_DATAGRAM("Error while reading DC system time to compute the SYNC0 start time", last_state);
        }

        // 2. Convert relative start time to absolute, round it to cycle time and apply a delay and shift in the cycle
        nanoseconds start_time = (nanoseconds(network_time) / cycle_time) * cycle_time + cycle_time + shift_cycle + start_delay;
        uint64_t start_time_raw = start_time.count();

        // 3. Apply start time
        broadcastWrite(reg::DC_START_TIME, &start_time_raw, sizeof(start_time_raw));

        //---------------------- Apply SYNC config ----------------------//
        // Pulse length (0x0982) is NOT written: it is r/- from ECAT on all ESCs
        // (datasheet sec2 2.15.4.2), the EEPROM owns it.

        // TODO: use a config in the slave to select the sync method
        uint8_t enable_dc_sync0 = 0x3;
        broadcastWrite(reg::DC_SYNC_ACTIVATION, &enable_dc_sync0, 1);

        // Drop the init-frame reference: it is seconds stale, so the first sync() waits for a fresh
        // cyclic sample rather than learn its target phase from it.
        last_ref_time_valid_ = false;

        // Project the DC cycle grid into the Timer's monotonic now() domain through a one-shot
        // wall<->monotonic offset sampled here (since_ecat_epoch() is wall-derived, now() is not):
        // this is the wall->monotonic conversion of the DC start boundary, so the anchor is truly
        // phase-aligned to the bus and the soft PLL only trims sub-cycle residual.
        nanoseconds monotonic = kickcat::now();
        nanoseconds ecat = since_ecat_epoch();
        return monotonic + (start_time - start_delay - shift_cycle - ecat);
    }


    void Bus::fetchReceivedTimes()
    {
        // ET1200 only: the mode must match the port the frame enters first, port 0 here (ESC datasheet sec. II 2.15.2.9).
        uint8_t processing_direction = 0;
        broadcastWrite(reg::DC_RECEIVE_TIME_LATCH_MODE, &processing_direction, sizeof(processing_direction));

        uint8_t dummy = 0;
        broadcastWrite(reg::DC_RECEIVED_TIME, &dummy, 1);

        for (auto& slave : slaves_)
        {
            auto error = [](DatagramState const& state)
            {
                THROW_ERROR_DATAGRAM("Error while fetching slave DC received times", state);
            };

            // Without DC an ESC has no DC register (ESC datasheet sec. I 17.3), a 2-port one not even the receive
            // times (sec. I 9.1.2): the access does not count.
            auto process = [&slave](DatagramHeader const*, uint8_t const* data, uint16_t wkc)
            {
                if ((wkc == 0) and (not slave.isDCSupport()))
                {
                    for (auto& time : slave.dc_received_time)
                    {
                        time = 0ns;
                    }
                    return DatagramState::OK;
                }
                if (wkc != 1)
                {
                    return DatagramState::INVALID_WKC;
                }

                for (int i = 0; i < 4; ++i)
                {
                    uint32_t raw_timestamp;
                    std::memcpy(&raw_timestamp, data + i * sizeof(uint32_t), sizeof(uint32_t));
                    slave.dc_received_time[i] = nanoseconds(raw_timestamp);
                }
                return DatagramState::OK;
            };
            link_->addDatagram(Command::FPRD, createAddress(slave.address, reg::DC_RECEIVED_TIME), nullptr, 16, process, error);

            auto process_ecat = [&slave](DatagramHeader const*, uint8_t const* data, uint16_t wkc)
            {
                if ((wkc == 0) and (not slave.isDCSupport()))
                {
                    slave.dc_ecat_received_time = 0ns;
                    return DatagramState::OK;
                }
                if (wkc != 1)
                {
                    return DatagramState::INVALID_WKC;
                }

                uint64_t raw_timestamp;
                std::memcpy(&raw_timestamp, data, sizeof(uint64_t));
                slave.dc_ecat_received_time = nanoseconds(raw_timestamp);

                return DatagramState::OK;
            };
            link_->addDatagram(Command::FPRD, createAddress(slave.address, reg::DC_ECAT_RECEIVED_TIME), nullptr, 8, process_ecat, error);
        }
        link_->processDatagrams();

        for (auto& slave : slaves_)
        {
            dc_info("Received times %d\n", slave.address);
            dc_info(  "Port 0: %" PRId64 "\n", slave.dc_received_time[0].count());
            dc_info(  "Port 1: %" PRId64 "\n", slave.dc_received_time[1].count());
            dc_info(  "Port 2: %" PRId64 "\n", slave.dc_received_time[2].count());
            dc_info(  "Port 3: %" PRId64 "\n", slave.dc_received_time[3].count());
            dc_info(  "EPU:    %" PRId64 "\n", slave.dc_ecat_received_time.count());

            nanoseconds delta = slave.dc_received_time[1] - slave.dc_received_time[0];
            dc_info("  T1 - T0 = %" PRId64 "\n",delta.count());
        }
    }


    void Bus::fetchReceivedTimesWithPortClosed(Slave& slave, uint8_t port)
    {
        uint16_t control = 0;
        readRegister(*link_, slave.address, reg::ESC_DL_CONTROL, control);
        control = static_cast<uint16_t>(control & ~TEMPORARY_LOOP);

        // Temporary setting: the ESC reopens the port by itself after about 1 s should the master stop here (not on
        // ESC10/ESC20, which lack it: sec. II 2.4.1).
        uint16_t const closed = static_cast<uint16_t>(control | (0x3 << (8 + 2 * port)) | TEMPORARY_LOOP);

        // A loop change applies at the end of the frame (sec. II 2.4.1): the copy sent behind it takes the new path and
        // may come back on the same port as the first one. A one-datagram exchange takes that extra frame up before a
        // burst of datagrams would pair it with the wrong copies.
        auto settle = [this, &slave]()
        {
            uint16_t status = 0;
            readRegister(*link_, slave.address, reg::ESC_DL_STATUS, status);
        };

        auto reopen = [this, &slave, control]()
        {
            constexpr int REOPEN_ATTEMPTS = 3;
            for (int attempt = 0; attempt < REOPEN_ATTEMPTS; ++attempt)
            {
                try
                {
                    writeRegister(*link_, slave.address, reg::ESC_DL_CONTROL, control);
                    return true;
                }
                catch (ErrorDatagram const&)
                {
                }
            }
            return false;
        };

        auto leftClosed = [this, &slave, control]()
        {
            dc_port_left_closed_ = true;
            dc_left_closed_address_ = slave.address;
            dc_left_closed_control_ = control;
        };

        try
        {
            writeRegister(*link_, slave.address, reg::ESC_DL_CONTROL, closed);
            settle();
            fetchReceivedTimes();
            fetchDL();
        }
        catch (...)
        {
            // The close may have taken effect even though its answer was lost.
            if (not reopen())
            {
                dc_error("Slave %d: port %d still closed after a failed DC measurement\n", slave.address, port);
                leftClosed();
            }
            throw;
        }

        if (not reopen())
        {
            leftClosed();
            THROW_ERROR("Port closed for the DC measurement could not be reopened");
        }
        settle();
    }


    result<Bus::RingPorts> Bus::findRingPorts()
    {
        if (not link_->isRingClosed())
        {
            return unexpected{RingError::NOT_CLOSED};
        }

        // Receive times latched on a closed ring describe no wiring: rebuild it from the scan and the port states.
        for (auto& slave : slaves_)
        {
            for (auto& time : slave.dc_received_time)
            {
                time = 0ns;
            }
            slave.dc_ecat_received_time = 0ns;
        }
        auto topology = getTopology(slaves_);
        if (not topology)
        {
            throw Error{toString(static_cast<TopologyError>(topology.error().value()))};
        }

        std::unordered_map<uint16_t, std::size_t> index;
        for (std::size_t i = 0; i < slaves_.size(); ++i)
        {
            index[slaves_[i].address] = i;
        }

        std::vector<uint8_t> wired(slaves_.size(), 0);
        int roots = 0;
        for (std::size_t i = 0; i < slaves_.size(); ++i)
        {
            TopologyLink const& link = topology->at(slaves_[i].address);
            wired[i] = static_cast<uint8_t>(wired[i] | (1 << link.entry_port));
            if (link.parent == slaves_[i].address)
            {
                ++roots;
            }
            else
            {
                std::size_t const parent = index.at(link.parent);
                wired[parent] = static_cast<uint8_t>(wired[parent] | (1 << link.parent_port));
            }
        }

        // The ring closes on the only open port that leads to no slave.
        RingPorts ports{0, 0};
        int free_ports = 0;
        for (std::size_t i = 0; i < slaves_.size(); ++i)
        {
            uint8_t const free = static_cast<uint8_t>(slaves_[i].openPorts() & ~wired[i]);
            for (uint8_t port = 0; port < 4; ++port)
            {
                if (free & (1 << port))
                {
                    ports.tail = i;
                    ports.tail_port = port;
                    ++free_ports;
                }
            }
        }

        if ((roots == 1) and (free_ports == 1))
        {
            return ports;
        }
        return unexpected{RingError::NO_SINGLE_OPENING};
    }


    namespace
    {
        // Frame walk over the bus tree, timing each DC slave's EPU passage from the entry of its segment
        // (ESC datasheet sec. I, 9.1.2.2: links are symmetric and every ESC has the same forwarding delay).
        class FrameWalk
        {
        public:
            FrameWalk(std::vector<Slave> const& slaves, std::unordered_map<uint16_t, TopologyLink> const& topology)
                : slaves_{slaves}
                , entry_(slaves.size(), 0)
                , children_(slaves.size())
                , epu_(slaves.size(), 0ns)
                , segment_(slaves.size(), NOT_TIMED)
            {
                std::unordered_map<uint16_t, std::size_t> index;
                for (std::size_t i = 0; i < slaves_.size(); ++i)
                {
                    index[slaves_[i].address] = i;
                }

                for (std::size_t i = 0; i < slaves_.size(); ++i)
                {
                    TopologyLink const& link = topology.at(slaves_[i].address);
                    entry_[i] = link.entry_port;
                    if (link.parent == slaves_[i].address)
                    {
                        roots_.push_back(i);
                    }
                    else
                    {
                        children_[index.at(link.parent)].push_back({link.parent_port, i});
                    }
                }

                for (std::size_t root : roots_)
                {
                    start(root, true);
                }
            }

            static constexpr std::size_t NOT_TIMED = static_cast<std::size_t>(-1);
            static constexpr nanoseconds MAX_DELTA = nanoseconds(uint64_t(1) << 31);

            // Segment the EPU time of a slave is relative to, NOT_TIMED if it could not be timed.
            std::size_t segment(std::size_t i) const
            {
                return segment_[i];
            }

            nanoseconds epu(std::size_t i) const
            {
                return epu_[i];
            }

            // The segment of a timed slave starts with the frame entering a master port.
            bool fromMaster(std::size_t i) const
            {
                return from_master_[segment_[i]];
            }

        private:
            // Slaves without receive times on a single path forward like a wire: skip to the first slave that is
            // timed, a leaf or a junction.
            std::size_t wireEnd(std::size_t node) const
            {
                while ((not slaves_[node].hasReceiveTimes()) and (children_[node].size() == 1))
                {
                    node = children_[node][0].second;
                }
                return node;
            }

            // Time a subtree from an unknown instant: its EPU times are only comparable among themselves.
            void start(std::size_t node, bool from_master)
            {
                std::size_t const end = wireEnd(node);
                if (slaves_[end].hasReceiveTimes())
                {
                    from_master_.push_back(from_master); // slaves without receive times in front count as wire
                    visit(end, 0ns, segments_++);
                    return;
                }
                for (auto const& [port, child] : children_[end])
                {
                    start(child, false);
                }
            }

            void visit(std::size_t node, nanoseconds entry_time, std::size_t segment)
            {
                Slave const& slave = slaves_[node];
                uint8_t const entry = entry_[node];

                uint32_t const ecat = static_cast<uint32_t>(slave.dc_ecat_received_time.count());
                uint32_t const in   = static_cast<uint32_t>(slave.dc_received_time[entry].count());
                epu_[node] = entry_time + nanoseconds(static_cast<uint32_t>(ecat - in));
                segment_[node] = segment;

                for (auto const& [port, child] : children_[node])
                {
                    std::size_t const target = wireEnd(child);
                    if (not slaves_[target].hasReceiveTimes())
                    {
                        start(child, false);
                        continue;
                    }

                    uint8_t const previous = slave.previousOpenPort(entry, port);
                    nanoseconds const round_trip = slave.receiveDelta(previous, port);
                    nanoseconds const span = slaves_[target].receiveSpan(entry_[target]);
                    if ((round_trip >= MAX_DELTA) or (span >= MAX_DELTA) or (span > round_trip))
                    {
                        start(target, false); // receive times that do not describe a round trip (closed ring)
                        continue;
                    }
                    nanoseconds const link = (round_trip - span) / 2;
                    visit(target, entry_time + slave.receiveDelta(entry, previous) + link, segment);
                }
            }

            std::vector<Slave> const& slaves_;
            std::vector<uint8_t> entry_;
            std::vector<std::vector<std::pair<uint8_t, std::size_t>>> children_;
            std::vector<std::size_t> roots_;
            std::vector<nanoseconds> epu_;
            std::vector<std::size_t> segment_;
            std::vector<bool> from_master_;
            std::size_t segments_{0};
        };
    }

    result<std::vector<Bus::DcPassTiming>> Bus::timeReceivedTimes(std::vector<Slave> const& slaves)
    {
        auto topology = getTopology(slaves);
        if (not topology)
        {
            return unexpected{topology.error()};
        }
        FrameWalk walk(slaves, *topology);

        std::vector<DcPassTiming> timings(slaves.size());
        for (std::size_t i = 0; i < slaves.size(); ++i)
        {
            Slave const& slave = slaves[i];
            TopologyLink const& link = topology->at(slave.address);
            DcPassTiming& timing = timings[i];
            timing.entry = link.entry_port;
            timing.ambiguous = link.ambiguous;
            timing.segment = walk.segment(i);
            timing.timed = (timing.segment != FrameWalk::NOT_TIMED);
            if (not timing.timed)
            {
                continue;
            }
            timing.from_master = walk.fromMaster(i);
            timing.epu = walk.epu(i);
        }
        return timings;
    }


    std::size_t Bus::referenceIndex() const
    {
        std::size_t reference = 0;
        for (std::size_t i = 0; i < slaves_.size(); ++i)
        {
            if (&slaves_[i] == dc_slave_)
            {
                reference = i;
            }
        }
        return reference;
    }


    nanoseconds Bus::delaysFromReference(std::vector<Slave> const& slaves, std::vector<DcPassTiming> const& timings,
                                         std::size_t reference, std::vector<nanoseconds>& delays,
                                         std::vector<bool>& timed, std::vector<bool>& relayed) const
    {
        DcPassTiming const& ref = timings[reference];
        delays.assign(slaves.size(), 0ns);
        timed.assign(slaves.size(), false);
        relayed.assign(slaves.size(), false);
        for (std::size_t i = 0; i < slaves.size(); ++i)
        {
            if (not slaves[i].isDCSupport())
            {
                continue;
            }

            // On a broken ring both frame copies leave the master together: a slave fed by the other master port
            // takes the reference time the master relays in the FRMW prefill (sendDriftCompensation()).
            DcPassTiming const& timing = timings[i];
            bool const same_segment = timing.timed and ref.timed and (timing.segment == ref.segment);
            bool const other_port = timing.timed and ref.timed and timing.from_master and ref.from_master;
            if (not (same_segment or other_port))
            {
                dc_error("DC slave %d: no propagation delay measured from the reference clock\n", slaves[i].address);
                continue;
            }
            timed[i] = true;
            relayed[i] = not same_segment;
            delays[i] = timing.epu - ref.epu;
        }
        return shiftRelayedDelays(delays, relayed);
    }


    void Bus::computePropagationDelay(nanoseconds master_time)
    {
        auto timings = timeReceivedTimes(slaves_);
        if (not timings)
        {
            throw Error{toString(static_cast<TopologyError>(timings.error().value()))};
        }
        dc_forward_ = std::move(*timings);
        std::size_t const reference = referenceIndex();

        std::vector<nanoseconds> delays;
        std::vector<bool> timed;
        std::vector<bool> relayed_slaves;
        dc_prefill_shift_ = delaysFromReference(slaves_, dc_forward_, reference, delays, timed, relayed_slaves);

        int relayed = 0;
        for (std::size_t i = 0; i < slaves_.size(); ++i)
        {
            Slave& slave = slaves_[i];
            if (not slave.isDCSupport())
            {
                continue;
            }

            slave.dc_time_offset = master_time - slave.dc_ecat_received_time;
            slave.delay = delays[i];

            DcPassTiming const& timing = dc_forward_[i];
            if (timing.entry != 0)
            {
                dc_info("DC slave %d is entered through port %d\n", slave.address, timing.entry);
            }
            if (timing.ambiguous)
            {
                dc_warning("DC slave %d: several wirings match the scan, its propagation delay may be wrong\n", slave.address);
            }
            if (timed[i] and (timing.segment != dc_forward_[reference].segment))
            {
                ++relayed;
            }
        }
        if (relayed > 0)
        {
            dc_warning("Ring open at DC initialization: the delays of %d DC slaves fed by the redundancy port stay "
                       "relative to it until DC is enabled on the closed ring\n", relayed);
        }

        // Apply propagation delay to slaves
        for (auto& slave : slaves_)
        {
            if (slave.isDCSupport())
            {
                dc_info("DC slave %d delay is %" PRId64 " from DC ref\n", slave.address, slave.delay.count());
                auto error = [](DatagramState const& state)
                {
                    THROW_ERROR_DATAGRAM("Error while applying slave DC delay", state);
                };

                auto process = [](DatagramHeader const*, uint8_t const*, uint16_t wkc)
                {
                    if (wkc != 1)
                    {
                        return DatagramState::INVALID_WKC;
                    }

                    return DatagramState::OK;
                };

                uint32_t raw_delay = static_cast<uint32_t>(slave.delay.count());
                link_->addDatagram(Command::FPWR, createAddress(slave.address, reg::DC_SYSTEM_TIME_DELAY), &raw_delay, sizeof(raw_delay), process, error);
            }
        }
        link_->processDatagrams();
    }


    void Bus::applyMasterTime()
    {
        auto error = [](DatagramState const& state)
        {
            THROW_ERROR_DATAGRAM("Error while applying slave DC offset", state);
        };

        auto process = [](DatagramHeader const*, uint8_t const*, uint16_t wkc)
        {
            if (wkc != 1)
            {
                return DatagramState::INVALID_WKC;
            }

            return DatagramState::OK;
        };

        for (auto& slave : slaves_)
        {
            if (not slave.isDCSupport())
            {
                continue;
            }
            int64_t raw_dc_time_diff = slave.dc_time_offset.count();
            dc_info("DC slave %d time offset is %" PRId64 " from DC ref\n", slave.address, slave.dc_time_offset.count());
            link_->addDatagram(Command::FPWR, createAddress(slave.address, reg::DC_SYSTEM_TIME_OFFSET), &raw_dc_time_diff, sizeof(raw_dc_time_diff), process, error);
        }
        link_->processDatagrams();
    }


    void Bus::sendDriftCompensation(std::function<void(DatagramState const&)> const& error)
    {
        nanoseconds now = since_ecat_epoch();
        uint64_t raw_now = static_cast<uint64_t>(now.count());

        // Slaves not matching the FRMW address write the payload to their own clock. Pre-fill it with the reference
        // time carried forward from the previous FRMW: slaves cut from the reference by a ring break only get the
        // redundancy copy, and keep tracking the reference clock rather than drift along with the master clock.
        // The FRMW return payload is the reference slave's live 0x0910 that the master can use to phase-lock its
        // cycle loop.
        if (relay_valid_)
        {
            raw_now = relay_ref_time_ + static_cast<uint64_t>((now - relay_stamp_).count());
        }
        raw_now -= static_cast<uint64_t>(dc_prefill_shift_.count());

        // Payload and stamp kept per FRMW in flight, for its own answer.
        uint8_t const slot = dc_prefill_next_;
        dc_prefill_next_ = static_cast<uint8_t>((dc_prefill_next_ + 1) % dc_prefills_.size());
        dc_prefills_[slot] = {raw_now, now};

        auto capture_ref = [this, slot](DatagramHeader const*, uint8_t const* data, uint16_t wkc)
        {
            if (wkc == 0)
            {
                last_ref_time_valid_ = false;
                dc_error("Invalid working counter:  %" PRIu16 "\n", wkc);
                return DatagramState::INVALID_WKC;
            }

            // Writers count in the wkc too: the payload coming back as sent means no copy passed the reference (or,
            // rarely, that the prediction was exact: one sample coasted).
            uint64_t read = 0;
            std::memcpy(&read, data, sizeof(uint64_t));
            if (read == dc_prefills_[slot].sent)
            {
                last_ref_time_valid_ = false;
                return DatagramState::OK;
            }
            last_ref_system_time_ = read;
            last_ref_time_valid_ = true;
            relay_ref_time_ = last_ref_system_time_;
            relay_stamp_ = dc_prefills_[slot].stamp;
            relay_valid_ = true;
            return DatagramState::OK;
        };
        static_assert(sizeof(capture_ref) <= 2 * sizeof(void*), "kept within std::function's inline storage: no allocation per cycle");
        link_->addDatagram(Command::FRMW, createAddress(dc_slave_->address, reg::DC_SYSTEM_TIME), &raw_now, sizeof(uint64_t), capture_ref, error);

        // Age of the drift timestamp when the caller flushes the datagrams: the payload
        // is already this stale when it leaves the master (live ripple investigation).
        // Compile-gated, argument not evaluated when DEBUG_DC_INFO is off.
        dc_info("DC drift timestamp age: %" PRId64 " ns\n", (since_ecat_epoch() - now).count());
    }


    void Bus::sendDCSyncCheck(std::function<void(DatagramState const&)> const& error)
    {
        for (auto& slave : slaves_)
        {
            if (not slave.isDCSupport() or &slave == dc_slave_)
            {
                continue;
            }

            slave.dc_time_diff.reset();
            auto process = [&slave](DatagramHeader const*, uint8_t const* data, uint16_t wkc)
            {
                if (wkc != 1)
                {
                    return DatagramState::INVALID_WKC;
                }

                uint32_t raw;
                std::memcpy(&raw, data, sizeof(raw));

                // Sign-magnitude: bit 31 set when the local copy is greater than or equal to the received time
                nanoseconds diff{raw & 0x7FFFFFFF};
                if (raw & 0x80000000)
                {
                    diff = -diff;
                }
                slave.dc_time_diff = diff;
                return DatagramState::OK;
            };

            link_->addDatagram(Command::FPRD, createAddress(slave.address, reg::DC_SYSTEM_TIME_DIFF), nullptr, sizeof(uint32_t), process, error);
        }
    }


    DCSyncStatus Bus::processDCSyncCheck(nanoseconds threshold, bool log_all)
    {
        bool drifting = false;
        bool unknown  = false;
        for (auto const& slave : slaves_)
        {
            if (not slave.isDCSupport() or &slave == dc_slave_)
            {
                continue;
            }

            if (not slave.dc_time_diff.has_value())
            {
                dc_warning("DC slave %d: time difference unknown\n", slave.address);
                unknown = true;
                continue;
            }

            nanoseconds const diff = *slave.dc_time_diff;
            if (abs(diff) > threshold)
            {
                dc_warning("DC slave %d NOT synchronized: drift = %" PRId64 " ns (threshold = %" PRId64 " ns)\n",
                           slave.address, diff.count(), threshold.count());
                drifting = true;
            }
            else if (log_all)
            {
                dc_info("DC slave %d synchronized: drift = %" PRId64 " ns\n", slave.address, diff.count());
            }
        }

        if (drifting)
        {
            return DCSyncStatus::NOT_SYNCHRONIZED;
        }
        if (unknown)
        {
            return DCSyncStatus::UNKNOWN;
        }
        return DCSyncStatus::SYNCHRONIZED;
    }


    bool Bus::isDCSynchronized(nanoseconds threshold, bool log_all)
    {
        auto error = [](DatagramState const& state)
        {
            dc_error("DC sync status: datagram %s\n", toString(state));
        };

        if (dc_slave_ == nullptr)
        {
            return false;
        }

        sendDCSyncCheck(error);
        link_->processDatagrams();

        return processDCSyncCheck(threshold, log_all) == DCSyncStatus::SYNCHRONIZED;
    }
}
