#include <inttypes.h>
#include <unordered_map>

#include "Bus.h"
#include "debug.h"
#include "Diagnostics.h"
#include "helpers.h"
#include "kickcat/OS/Timer.h"

namespace kickcat
{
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
        // Trigger latch time on received registers whenever the frame pass by the port 0-3.
        // Master time is sampled before sending the latch frame: the offsets are computed
        // against the latched receive times, sampling after the round trip would inflate
        // every offset by one full round trip.
        nanoseconds now = since_ecat_epoch();
        fetchReceivedTimes();
        computePropagationDelay(now);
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
        // ET1200 latches correctly only in the mode matching the measurement direction (processing here): ESC
        // datasheet sec. I 9.1.2.1 prescribes this write to all slaves; others ignore it (0 is the safe value).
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
                    start(root);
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
            void start(std::size_t node)
            {
                std::size_t const end = wireEnd(node);
                if (slaves_[end].hasReceiveTimes())
                {
                    visit(end, 0ns, segments_++);
                    return;
                }
                for (auto const& [port, child] : children_[end])
                {
                    start(child);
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
                        start(child);
                        continue;
                    }

                    uint8_t const previous = slave.previousOpenPort(entry, port);
                    nanoseconds const round_trip = slave.receiveDelta(previous, port);
                    nanoseconds const span = slaves_[target].receiveSpan(entry_[target]);
                    if ((round_trip >= MAX_DELTA) or (span >= MAX_DELTA) or (span > round_trip))
                    {
                        start(target); // receive times that do not describe a round trip (closed ring)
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
            std::size_t segments_{0};
        };
    }

    void Bus::computePropagationDelay(nanoseconds master_time)
    {
        std::unordered_map<uint16_t, TopologyLink> topology = getTopology(slaves_);
        FrameWalk walk(slaves_, topology);

        std::size_t reference = 0;
        for (std::size_t i = 0; i < slaves_.size(); ++i)
        {
            if (&slaves_[i] == dc_slave_)
            {
                reference = i;
            }
        }

        for (std::size_t i = 0; i < slaves_.size(); ++i)
        {
            Slave& slave = slaves_[i];
            if (not slave.isDCSupport())
            {
                continue;
            }

            slave.dc_time_offset = master_time - slave.dc_ecat_received_time;
            slave.delay = 0ns;

            TopologyLink const& link = topology.at(slave.address);
            if (link.entry_port != 0)
            {
                dc_info("DC slave %d is entered through port %d\n", slave.address, link.entry_port);
            }
            if (link.ambiguous)
            {
                dc_warning("DC slave %d: several wirings match the scan, its propagation delay may be wrong\n", slave.address);
            }

            if ((walk.segment(i) == FrameWalk::NOT_TIMED) or (walk.segment(i) != walk.segment(reference)))
            {
                dc_error("DC slave %d: no propagation delay measured from the reference clock\n", slave.address);
                continue;
            }
            slave.delay = walk.epu(i) - walk.epu(reference);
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

                auto process = [&slave](DatagramHeader const*, uint8_t const*, uint16_t wkc)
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
        auto capture_ref = [this, now](DatagramHeader const*, uint8_t const* data, uint16_t wkc)
        {
            if (wkc == 0)
            {
                last_ref_time_valid_ = false;
                dc_error("Invalid working counter:  %" PRIu16 "\n", wkc);
                return DatagramState::INVALID_WKC;
            }
            std::memcpy(&last_ref_system_time_, data, sizeof(uint64_t));
            last_ref_time_valid_ = true;
            relay_ref_time_ = last_ref_system_time_;
            relay_stamp_ = now;
            relay_valid_ = true;
            return DatagramState::OK;
        };
        link_->addDatagram(Command::FRMW, createAddress(dc_slave_->address, reg::DC_SYSTEM_TIME), &raw_now, sizeof(uint64_t), capture_ref, error);

        // Age of the drift timestamp when the caller flushes the datagrams: the payload
        // is already this stale when it leaves the master (live ripple investigation).
        // Compile-gated, argument not evaluated when DEBUG_DC_INFO is off.
        dc_info("DC drift timestamp age: %" PRId64 " ns\n", (since_ecat_epoch() - now).count());
    }


    void Bus::sendDCSyncCheck(std::function<void(DatagramState const&)> const& error)
    {
        if (dc_slave_ == nullptr)
        {
            return;
        }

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
        if (dc_slave_ == nullptr)
        {
            return DCSyncStatus::NOT_SYNCHRONIZED;
        }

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
