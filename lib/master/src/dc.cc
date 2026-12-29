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

        //-------- Apply propagation delay and system time offset -------//
        nanoseconds now;
        fetchDL();
        bool const ring_closed = link_->isRingClosed();
        if (ring_closed)
        {
            now = latchOnOpenedRing();
        }
        else
        {
            now = latchReceivedTimes();
        }

        // With port 0 leading to the master (ESC datasheet sec. I 3.7), only the slaves behind a broken redundancy
        // ring have it closed: the first of them in scan order is the one next to the break, the others follow.
        std::size_t measured = 0;
        while ((measured < slaves_.size()) and (slaves_[measured].activePorts() & Slave::PORT0))
        {
            ++measured;
        }
        if (measured < slaves_.size())
        {
            if (not link_->hasRedundancy())
            {
                dc_error("Slave %d is not fed through port 0: port 0 must lead to the master (ESC datasheet sec. I 3.7)\n",
                         slaves_[measured].address);
                THROW_ERROR("A slave is entered through a port other than 0");
            }
            dc_warning("Slave %d and the %zu after it are not fed through port 0 (redundancy ring broken, or wiring): "
                       "they keep a delay of 0\n", slaves_[measured].address, slaves_.size() - measured - 1);
        }

        computePropagationDelay(now, measured);
        if (ring_closed)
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
        for (auto& slave : slaves_)
        {
            auto error = [](DatagramState const& state)
            {
                THROW_ERROR_DATAGRAM("Error while fetching slave DC received times", state);
            };

            auto process = [&slave](DatagramHeader const*, uint8_t const* data, uint16_t wkc)
            {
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
        constexpr uint16_t TEMPORARY_LOOP = 1 << 1;    // ESC DL control 0x0100[1]
        constexpr uint16_t LOOP_CLOSED = 0x3;           // ESC DL control 0x0100[9:8] for port 0, 2 bits per port
        constexpr nanoseconds LATER_HALF = nanoseconds(uint64_t(1) << 31); // half the 32-bit receive time range

        struct SlavePort
        {
            std::size_t slave;
            uint8_t port;
        };

        // On a closed ring exactly one open port leads to no slave: the one wired to the redundancy NIC. The children
        // of a slave take its downstream ports in processing order (3, 1, 2).
        SlavePort ringTail(std::vector<Slave>& slaves)
        {
            std::unordered_map<uint16_t, uint16_t> const topology = getTopology(slaves);
            std::unordered_map<uint16_t, int> children;
            for (auto const& [child, parent] : topology)
            {
                if (child != parent)
                {
                    ++children[parent];
                }
            }

            std::vector<SlavePort> free_ports;
            for (std::size_t i = 0; i < slaves.size(); ++i)
            {
                int linked = children[slaves[i].address];
                uint8_t const open = slaves[i].activePorts();
                for (uint8_t port : {3, 1, 2})
                {
                    if (not (open & (1 << port)))
                    {
                        continue;
                    }
                    if (linked > 0)
                    {
                        --linked;
                        continue;
                    }
                    free_ports.push_back({i, port});
                }
            }
            if (free_ports.size() != 1)
            {
                THROW_ERROR("Redundancy ring without a single port back to the master");
            }
            return free_ports[0];
        }
    }


    nanoseconds Bus::latchReceivedTimes()
    {
        // Trigger latch time on received registers whenever the frame pass by the port 0-3.
        // Master time is sampled before sending the latch frame: the offsets are computed
        // against the latched receive times, sampling after the round trip would inflate
        // every offset by one full round trip.
        nanoseconds const now = since_ecat_epoch();
        uint8_t dummy = 0;
        broadcastWrite(reg::DC_RECEIVED_TIME, &dummy, 1);
        fetchReceivedTimes();
        return now;
    }


    nanoseconds Bus::latchOnOpenedRing()
    {
        // Receive times latched on a closed ring describe no round trip: the frame leaves through the tail and the
        // other copy enters there. The tail port is closed meanwhile with the temporary setting, which the ESC undoes by
        // itself should the master stop here (ESC datasheet sec. II 2.4.1).
        SlavePort const tail = ringTail(slaves_);
        Slave& slave = slaves_[tail.slave];
        uint16_t control = 0;
        readRegister(*link_, slave.address, reg::ESC_DL_CONTROL, control);
        control = static_cast<uint16_t>(control & ~TEMPORARY_LOOP);
        uint16_t const closed = static_cast<uint16_t>(control | (LOOP_CLOSED << (8 + 2 * tail.port)) | TEMPORARY_LOOP);

        // A loop change applies at the end of the frame (sec. II 2.4.1): the frame behind it may still take the old
        // path, so a single read takes it up.
        auto settle = [this, &slave]()
        {
            uint16_t status = 0;
            readRegister(*link_, slave.address, reg::ESC_DL_STATUS, status);
        };

        writeRegister(*link_, slave.address, reg::ESC_DL_CONTROL, closed);
        settle();
        settle(); // on the new path: the frame comes back through the nominal port once the ring is open
        if (link_->isRingClosed())
        {
            writeRegister(*link_, slave.address, reg::ESC_DL_CONTROL, control);
            THROW_ERROR("The port closed to open the redundancy ring is not the one wired back to the master");
        }

        nanoseconds const now = latchReceivedTimes();
        fetchDL();
        writeRegister(*link_, slave.address, reg::ESC_DL_CONTROL, control);
        settle();
        return now;
    }


    namespace
    {
        // Find and consume an unconsumed port on parent (search order: 3 - 1 - 2 - 0)
        uint8_t parentPort(uint8_t& consumed_ports)
        {
            uint8_t parent_port = 0;
            uint8_t b = consumed_ports;

            if (b & Slave::PORT3)
            {
                parent_port = 3;
                b &= ~Slave::PORT3;
            }
            else if (b & Slave::PORT1)
            {
                parent_port = 1;
                b &= ~Slave::PORT1;
            }
            else if (b & Slave::PORT2)
            {
                parent_port = 2;
                b &= ~Slave::PORT2;
            }
            else if (b & Slave::PORT0)
            {
                parent_port = 0;
                b &= ~Slave::PORT0;
            }

            consumed_ports = b;
            return parent_port;
        }
    }

    void Bus::computePropagationDelay(nanoseconds master_time, std::size_t measured)
    {
        // Get topology to find parent relationships
        std::unordered_map<uint16_t, uint16_t> topology = getTopology(slaves_);

        // Map to track consumed ports per slave (bitmap: ....3210)
        std::unordered_map<uint16_t, uint8_t> consumed_ports;
        // Map to track entry port per slave
        std::unordered_map<uint16_t, uint8_t> entry_ports;

        // Initialize consumed ports with active ports for all slaves
        for (auto& slave : slaves_)
        {
            consumed_ports[slave.address] = slave.activePorts();
        }

        // Set DC reference slave time offset
        dc_slave_->dc_time_offset = master_time - dc_slave_->dc_ecat_received_time;
        dc_slave_->delay = 0ns;

        // Process all slaves in order
        uint16_t parenthold = 0;
        for (std::size_t index = 0; index < slaves_.size(); ++index)
        {
            Slave& slave = slaves_[index];
            if (slave.isDCSupport())
            {
                // Compute time offset from ref clock
                slave.dc_time_offset = master_time - slave.dc_ecat_received_time;
                if (index >= measured)
                {
                    slave.delay = 0ns;
                    continue;
                }

                // Port 0 leads to the master (ESC datasheet sec. I 3.7): every other port latches the frame after it.
                // portDelta() keeps that order across a wrap of the 32-bit receive times.
                uint8_t const active = slave.activePorts();
                for (uint8_t port = 1; port < 4; ++port)
                {
                    if ((active & (1 << port)) and (slave.portDelta(port, 0) >= LATER_HALF))
                    {
                        dc_error("Slave %d is entered through port %d: port 0 must lead to the master (ESC datasheet "
                                 "sec. I 3.7)\n", slave.address, port);
                        THROW_ERROR("A slave is entered through a port other than 0");
                    }
                }
                uint8_t const entry_port = 0;
                entry_ports[slave.address] = entry_port;

                // Consume entry port from consumed ports
                consumed_ports[slave.address] &= ~(1 << entry_port);

                // Find DC parent (walk up parent chain until we find a DC slave or master)
                Slave* parent_slave = nullptr;
                uint16_t parent_address = topology[slave.address];

                // Walk up parent chain until we find a DC slave or master
                // Note: a slave that is its own parent (topology[address] == address) is connected to master
                // Skip self to avoid finding ourselves as our own parent
                if (parent_address != slave.address)
                {
                    while (parent_address != 0)
                    {
                        Slave* candidate = findSlaveByAddress(slaves_, parent_address);
                        if (candidate and candidate->isDCSupport())
                        {
                            parent_slave = candidate;
                            break;
                        }

                        if (parent_address == topology[parent_address])
                        {
                            break;
                        }

                        parent_address = topology[parent_address];
                    }
                }

                // Only calculate propagation delay if slave has a DC parent and is not the DC reference
                if (parent_slave != nullptr and &slave != dc_slave_)
                {
                    // Find port on parent this slave is connected to
                    uint8_t parent_port = parentPort(consumed_ports[parent_slave->address]);

                    // If parent has only one link (topology == 1), use parent's entry port
                    if (parent_slave->countOpenPorts() == 1)
                    {
                        parent_port = entry_ports[parent_slave->address];
                    }

                    nanoseconds entry_to_prev_delta = 0ns;
                    nanoseconds parent_prev_to_entry_delta = 0ns;

                    // Round-trip time through the child branch as seen from the parent
                    nanoseconds parent_port_to_prev_delta = parent_slave->portDelta(parent_port,
                                                                                    parent_slave->prevPort(parent_port));

                    // Round-trip time through this slave's own children (0 if leaf node)
                    if (slave.countOpenPorts() > 1)
                    {
                        entry_to_prev_delta = slave.portDelta(slave.prevPort(entry_port), entry_port);
                    }

                    // Check if this slave is NOT the first child on this parent branch
                    bool is_first_child = true;

                    size_t current_index = 0;
                    size_t parent_index = 0;
                    for (size_t i = 0; i < slaves_.size(); ++i)
                    {
                        if (&slaves_[i] == &slave)
                        {
                            current_index = i;
                        }
                        if (&slaves_[i] == parent_slave)
                        {
                            parent_index = i;
                        }
                    }

                    if (current_index > parent_index + 1)
                    {
                        for (size_t i = parent_index + 1; i < current_index; ++i)
                        {
                            if (slaves_[i].isDCSupport() and
                                topology[slaves_[i].address] == parent_slave->address)
                            {
                                is_first_child = false;
                                break;
                            }
                        }
                    }

                    if (not is_first_child)
                    {
                        parent_prev_to_entry_delta = parent_slave->portDelta(parent_slave->prevPort(parent_port),
                                                                             entry_ports[parent_slave->address]);
                    }

                    // ESC-specific difference between processing and forwarding delay.
                    // Should be parsed from the ESI per slave - 0 as fallback.
                    constexpr nanoseconds tDiff = 0ns;

                    // If child's internal round-trip exceeds parent's view of the branch,
                    // the subtraction would yield a negative delay - negate dt1 to compensate.
                    if (entry_to_prev_delta > parent_port_to_prev_delta)
                    {
                        entry_to_prev_delta = -entry_to_prev_delta;
                    }

                    // Spec formula: tAB = ((tA1 - tA0) - (tB1 - tB0) + tDiff) / 2
                    nanoseconds prop_delay = (parent_port_to_prev_delta - entry_to_prev_delta + tDiff) / 2;
                    slave.delay = prop_delay + parent_prev_to_entry_delta + parent_slave->delay;
                }
                else
                {
                    // No DC parent found (connected directly to master or through non-DC slaves)
                    // Delay is 0 (or could be calculated differently if needed)
                    slave.delay = 0ns;
                }

                // Clear parenthold since this branch has DC slave
                parenthold = 0;
            }
            else
            {
                // Non-DC slave
                uint16_t parent_address = topology[slave.address];

                // If non-DC slave found on first position on branch, hold root parent
                if (parent_address != 0 and parent_address != topology[parent_address])
                {
                    Slave* parent = findSlaveByAddress(slaves_, parent_address);
                    if (parent and parent->countOpenPorts() > 2)
                    {
                        parenthold = parent_address;
                    }
                }

                // If branch has no DC slaves, consume port on root parent
                if (parenthold != 0 and slave.countOpenPorts() == 1)
                {
                    parentPort(consumed_ports[parenthold]);
                    parenthold = 0;
                }
            }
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
        uint64_t raw_now = now.count();

        // Slaves not matching the FRMW address write the payload to their own clock. Pre-fill it
        // with master time: slaves cut from the reference by a ring split track master time instead
        // of being slammed to zero by the redundancy frame copy. The FRMW return payload is the
        // reference slave's live 0x0910 that the master can use to phase-lock its cycle loop.
        auto capture_ref = [this](DatagramHeader const*, uint8_t const* data, uint16_t wkc)
        {
            if (wkc == 0)
            {
                last_ref_time_valid_ = false;
                dc_error("Invalid working counter:  %" PRIu16 "\n", wkc);
                return DatagramState::INVALID_WKC;
            }
            std::memcpy(&last_ref_system_time_, data, sizeof(uint64_t));
            last_ref_time_valid_ = true;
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
