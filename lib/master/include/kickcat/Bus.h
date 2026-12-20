#ifndef KICKCAT_BUS_H
#define KICKCAT_BUS_H

#include <array>
#include <vector>

#include "kickcat/Error.h"
#include "kickcat/Frame.h"
#include "kickcat/Result.h"
#include "AbstractLink.h"
#include "Diagnostics.h"
#include "Slave.h"

namespace kickcat
{
    class Timer;

    enum MailboxStatusFMMU : uint8_t
    {
        NONE        = 0,
        READ_CHECK  = (1 << 0),
        WRITE_CHECK = (1 << 1),
    };
    constexpr MailboxStatusFMMU operator|(MailboxStatusFMMU a, MailboxStatusFMMU b)
    {
        return static_cast<MailboxStatusFMMU>(static_cast<uint8_t>(a) | static_cast<uint8_t>(b));
    }
    constexpr bool operator&(MailboxStatusFMMU a, MailboxStatusFMMU b)
    {
        return (static_cast<uint8_t>(a) & static_cast<uint8_t>(b)) != 0;
    }

    enum class DCSyncStatus
    {
        SYNCHRONIZED,       // every DC slave read back a time difference within the threshold
        NOT_SYNCHRONIZED,   // at least one DC slave read back a time difference above the threshold
        UNKNOWN,            // no time difference above the threshold, but at least one read failed (or none was sent)
    };

    class Bus
    {
    public:
        Bus(std::shared_ptr<AbstractLink> link);
        ~Bus() = default;

        // Enable user to adapt defaults values if they dont fit the current application (i.e. unit tests)
        void configureWaitLatency(nanoseconds tiny, nanoseconds big)
        { tiny_wait = tiny; big_wait = big; }

        // set the bus from an unknown state to PREOP state
        // 0ms disables the watchdog
        void init(nanoseconds watchdog = 100ms);

        /// \brief Enable Distributed Clock
        /// \details  Shall be called in PRE-OP, but some slaves needs a call in INIT.
        ///           On a closed redundancy ring the propagation delays are measured twice with the ring opened
        ///           (ESC DL control loop settings): from the nominal port with the port facing the redundancy one
        ///           closed, and from the redundancy port with the port facing the nominal one closed. The second
        ///           measurement gives the delays the slaves cut from the nominal port take on a cable break.
        /// \param    cycle_time    Duration of the slave cycle time
        /// \param    shift_cycle   When the DC SYNC0 shall be generated in the cycle
        /// \param    start_delay   Delay before activating the DC cycle
        /// \return   a now()-domain sync point for Timer::start, phase-aligned to the slaves DC cycle
        nanoseconds enableDC(nanoseconds cycle_time = 1ms, nanoseconds shift_cycle = 500us, nanoseconds start_delay = 100ms);

        /// \return the number of slaves detected on the bus
        int32_t detectedSlaves() const;

        /// \return the number of slaves detected on the bus
        int32_t detectSlaves();

        /// \brief Enable ECAT Interrupt
        /// \param Event    that trigger the interrupt to enable
        /// \param callback callback to be called whenever the IRQ trigger (rising edge)
        void enableIRQ(enum EcatEvent event, std::function<void()> callback);
        void disableIRQ(enum EcatEvent);

        // request a state for all slaves
        void requestState(State request);

        // request a state for a single slave (FPWR AL_CONTROL at its address),
        // so one slave can be transitioned without commanding the whole bus.
        void requestState(Slave& slave, State request);

        // Get the state a specific slave
        State getCurrentState(Slave& slave);

        // wait for all slaves to reached a state
        // background_task may be used to keep updated PDO while waiting for a particular state.
        void waitForState(State request, nanoseconds timeout, std::function<void()> background_task = [](){});

        // wait for a single slave to reach a state
        void waitForState(Slave& slave, State request, nanoseconds timeout, std::function<void()> background_task = [](){});

        /// \brief Select and validate the preferred mailbox status check mode.
        /// \details Must be called during PRE_OP, before createMapping(). Validates that all
        ///          mailbox-capable slaves have enough FMMUs for the requested mode. Throws on error.
        ///          When set, createMapping() transparently integrates bit-wise FMMU mapping so that
        ///          mailbox status flags (can_read / can_write) are updated in the LRD/LRW callbacks.
        /// \param mode  READ_CHECK, WRITE_CHECK, or both OR'd together
        void configureMailboxStatusCheck(MailboxStatusFMMU mode);

        /// \return the currently configured mailbox status FMMU mode
        MailboxStatusFMMU mailboxStatusFMMUMode() const { return mailbox_status_fmmu_; }

        // create the mapping between slaves PI and client buffer
        [[deprecated("pass the iomap size so it can be bounds-checked: createMapping(uint8_t*, std::size_t)")]]
        void createMapping(uint8_t* iomap);
        /// \brief Like createMapping(iomap), but throws if iomap_size cannot hold the process image.
        void createMapping(uint8_t* iomap, std::size_t iomap_size);

        /// \brief Bind the slaves process data to iomap and build the cyclic frames, without touching the slaves.
        /// \details Each slave input/output must hold its logical address and byte size: createMapping() sets them,
        ///          or the slaves were configured by other means. The mailbox status check additionally needs the
        ///          FMMUs createMapping() programs. Throws if a block does not fit in a frame or if iomap_size
        ///          cannot hold the process image.
        void mapProcessImage(uint8_t* iomap, std::size_t iomap_size);

        std::vector<Slave>& slaves() { return slaves_; }

        // asynchrone read/write/mailbox/state methods
        // It enable users to do one or multiple operations in a row, process something, and process all awaiting frames.
        void sendGetALStatus(Slave& slave, std::function<void(DatagramState const&)> const& error);
        void sendGetDLStatus(Slave& slave, std::function<void(DatagramState const&)> const& error);

        void sendLogicalRead(std::function<void(DatagramState const&)> const& error);
        void sendLogicalWrite(std::function<void(DatagramState const&)> const& error);
        void sendLogicalReadWrite(std::function<void(DatagramState const&)> const& error);
        void sendMailboxesReadChecks (std::function<void(DatagramState const&)> const& error);  // Fetch in  mailboxes states (full/empty) of compatible slaves
        void sendMailboxesWriteChecks(std::function<void(DatagramState const&)> const& error);  // Fetch out mailboxes states (full/empty) of compatible slaves
        void sendNop(std::function<void(DatagramState const&)> const& error);                   // Send a NOP datagram
        void processAwaitingFrames();

        // Process messages (read or write slave mailbox) - one at once per slave.
        void sendReadMessages(std::function<void(DatagramState const&)> const& error);
        void sendWriteMessages(std::function<void(DatagramState const&)> const& error);
        void sendRefreshErrorCounters(std::function<void(DatagramState const&)> const& error);

        // helpers around start/finalize operations
        void finalizeDatagrams(); // send a frame if there is awaiting datagram inside
        void processDataRead(std::function<void(DatagramState const&)> const& error);
        void processDataWrite(std::function<void(DatagramState const&)> const& error);
        void processDataReadWrite(std::function<void(DatagramState const&)> const& error);

        void checkMailboxes( std::function<void(DatagramState const&)> const& error);
        void processMessages(std::function<void(DatagramState const&)> const& error);

        /// \brief  Send drift compensation datagrams to maintain DC synchronization
        /// \details Sends one FRMW on the DC reference clock slave's system time register (0x0910): the reference
        ///          clock time it reads is written to every other DC slave, which corrects its drift against it.
        ///          The payload is pre-filled with the reference time of the previous FRMW, carried forward by the
        ///          master clock: slaves cut from the reference clock by a ring break receive the redundancy copy
        ///          without the reference read and keep tracking the reference time from it.
        ///          On a redundancy ring measured by enableDC(), the working counters of the two FRMW copies tell
        ///          where the ring broke: the delays precomputed for that cut are written at once, then the receive
        ///          times of the broken ring are measured and the delays corrected, all through datagrams appended to
        ///          the following cycles. A heal writes the delays of the closed ring back.
        ///          Called cyclically during process data exchange, and repeatedly (15 000 times) during
        ///          static drift compensation at DC initialization.
        /// \param  error  Callback invoked when a datagram error occurs
        void sendDriftCompensation(std::function<void(DatagramState const&)> const& error);

        /// \brief  Queue a read of the system time difference register (0x092C) of each DC slave but the reference.
        /// \details Each read that succeeds stores its value in Slave::dc_time_diff. A read that fails (lost frame,
        ///          invalid working counter) is reported through error and leaves Slave::dc_time_diff empty.
        ///          Evaluate the result with processDCSyncCheck() once the frames are processed.
        /// \param  error  Callback invoked when a datagram error occurs
        void sendDCSyncCheck(std::function<void(DatagramState const&)> const& error);

        /// \brief  Evaluate the time differences read by the last sendDCSyncCheck().
        /// \param  threshold  Maximum acceptable time difference in nanoseconds
        /// \param  log_all    Log every slave's time difference, not only the ones above the threshold
        /// \return NOT_SYNCHRONIZED if a slave is above the threshold, even when other reads failed.
        ///         Otherwise UNKNOWN if a read failed, else SYNCHRONIZED.
        DCSyncStatus processDCSyncCheck(nanoseconds threshold = 1000ns, bool log_all = false);

        // Latch (BWR 0x0900) then read every slave's DC receive times: needed by getTopology() to find
        // the slaves entered through a port other than port 0.
        void fetchReceivedTimes();

        /// \brief  Check if distributed clocks are synchronized
        /// \details Reads the system time difference register (0x092C) of each DC slave.
        ///          The value converges to zero when the slave is synchronized with the reference clock.
        /// \param  threshold  Maximum acceptable time difference in nanoseconds
        /// \return true if all DC slaves are synchronized within the given threshold,
        ///         false if any status could not be read (lost frame, invalid working counter)
        [[deprecated("a lost frame is indistinguishable from a drift: use sendDCSyncCheck() and processDCSyncCheck()")]]
        bool isDCSynchronized(nanoseconds threshold = 1000ns, bool log_all = false);


        enum Access
        {
            PARTIAL = 0,
            COMPLETE = 1,
            EMULATE_COMPLETE = 2
        };

        // Note: timeout is used on a per message basis: if complete access is emulated,
        // global call timeout will be at most N * timeout (with N the number of subindex to reached)
        void readSDO (Slave& slave, uint16_t index, uint8_t subindex, Access CA, void* data, uint32_t* data_size, nanoseconds timeout = 1s);
        void writeSDO(Slave& slave, uint16_t index, uint8_t subindex, Access CA, void const* data, uint32_t data_size, nanoseconds timeout = 1s);

        using FoEProgress = std::function<void(uint32_t bytes_transferred)>;

        /// \brief Read a file from the slave (FoE upload). Throws ErrorFoE on an FoE error (see FoE::errorToString()).
        /// \param timeout     Maximum time for each exchange with the slave, not for the whole transfer
        /// \param progress    Called at each mailbox poll during the transfer
        void readFoE (Slave& slave, std::string const& name, uint32_t password, std::vector<uint8_t>& file,
                      nanoseconds timeout = 5s, FoEProgress const& progress = [](uint32_t){});

        /// \brief Write a file to the slave (FoE download). Throws ErrorFoE on an FoE error (see FoE::errorToString()).
        /// \param timeout     Maximum time for each exchange with the slave, not for the whole transfer
        /// \param progress    Called at each mailbox poll during the transfer
        void writeFoE(Slave& slave, std::string const& name, uint32_t password, std::vector<uint8_t> file,
                      nanoseconds timeout = 5s, FoEProgress const& progress = [](uint32_t){});

        /// \brief Move the slave to the Bootstrap state (firmware update over FoE): INIT, bootstrap mailbox
        ///        layout from the SII, then BOOT. The slave mailbox then uses the bootstrap layout.
        /// \details The other slaves are not touched: the bus shall not be exchanging process data.
        ///          Messages still queued in the slave mailbox are dropped. If the transition fails, the slave is brought
        ///          back to INIT with the standard mailbox layout; when even that cannot be confirmed, its state is
        ///          unknown and the bus needs a new init().
        void enterBootstrap(Slave& slave, nanoseconds timeout = 3s);

        /// \brief Move the slave from the Bootstrap state back to PRE-OP, with the standard mailbox layout.
        /// \details A slave that restarts when leaving the Bootstrap state (e.g. to boot a new firmware) needs a
        ///          new init() instead.
        void exitBootstrap(Slave& slave, nanoseconds timeout = 3s);

        /// \brief  Add a gateway message to the bus
        /// \param  raw_message         A raw EtherCAT mailbox message
        /// \param  raw_message_size    Size of the mailbox message (shall be less or equal of the actual storage size)
        /// \param  gateway_index       Index to link the request to the client in the gateway mechanism.
        /// \return nullptr if message cannot be added (malformed, bad address, unsupported protocol, etc.), a handle on the message otherwise
        std::shared_ptr<mailbox::request::GatewayMessage> addGatewayMessage(uint8_t const* raw_message, int32_t raw_message_size, uint16_t gateway_index);

        /// \brief Install a master-side response mailbox to serve ETG.1510 (address == 0) requests.
        ///        Non-owning; pass nullptr to detach. Install before init().
        void setMasterMailbox(mailbox::response::Mailbox* mbx) { master_mailbox_ = mbx; }

        void clearErrorCounters();

        // Helpers for broadcast commands, mainly for init purpose
        /// \return working counter
        uint16_t broadcastRead(uint16_t ADO, uint16_t data_size);

        /// \brief Phase-lock a cyclic Timer to the DC reference clock. Call once per cycle after the
        ///        process-data exchange (which captures the reference slave's 0x0910 via the FRMW
        ///        drift datagram) and before Timer::wait_next_tick. A no-op until a valid reference
        ///        has been captured (DC enabled and the drift datagram answered), so it is safe to
        ///        call unconditionally. This is the canonical way to discipline the master cadence
        ///        to DC.
        void sync(Timer& timer) const;

        /// \return working counter
        uint16_t broadcastWrite(uint16_t ADO, void const* data, uint16_t data_size);
        void setAddresses();

        // Slave SII eeprom helpers
        void fetchEeprom();
        bool areEepromReady();
        void readEeprom(uint16_t address, std::vector<Slave*> const& slaves, std::function<void(Slave&, uint32_t word)> apply);

        bool isEepromAcknowledged(Slave& slave);
        void writeEeprom(Slave& slave, uint16_t address, void* data, uint16_t size);

        void resetSlaves(nanoseconds watchdog);
        void fetchESC();
        void fetchDL();

        // mailbox helpers
        /// \param on_poll Called after each mailbox poll while the message is running
        void waitForMessage(std::shared_ptr<mailbox::request::AbstractMessage> message,
                            std::function<void()> const& on_poll = [](){});

    protected: // for unit testing
        // helper with trivial bus management (write then read)
        void processFrames();

        template<typename T>
        std::tuple<DatagramHeader const*, T const*, uint16_t> nextDatagram();

        // INIT state methods

        void configureMailboxes();
        void addMailboxConfiguration(Slave& slave);
        void addMailboxHandlers(Slave& slave);
        void switchMailboxLayout(Slave& slave, bool bootstrap);

        // mapping helpers
        void detectMapping();
        void assignLogicalAddresses();
        void buildFrames();
        void readMappedPDO(Slave& slave, uint16_t index);
        void configureFMMUs();
        void configureMailboxFMMUs();

        // DC timings of one propagation delay measurement, per slave in bus order.
        struct DcPassTiming
        {
            bool timed{false};
            std::size_t segment{0};         // EPU passages of one segment share their time origin
            bool from_master{false};        // the segment origin is the frame entering through a master port
            std::size_t parent{0};          // own index when linked to the master
            uint8_t parent_port{0};
            uint8_t entry{0};
            uint8_t open{0};                // open ports during the measurement
            bool ambiguous{false};
            nanoseconds epu{0};
            std::array<nanoseconds, 4> port_time{};  // frame received at each open port, segment origin

            uint8_t previousOpenPort(uint8_t port) const;
        };

        // DC helpers
        void computePropagationDelay(nanoseconds master_time); // Master time (ref point is EtherCAT epoch, NOT UNIX epoch)
        void applyMasterTime();
        void latchReceivedTimes(uint8_t latch_mode);
        void fetchReceivedTimesWithPortClosed(Slave& slave, uint8_t port, uint8_t latch_mode);
        static result<std::vector<DcPassTiming>> timeReceivedTimes(std::vector<Slave> const& slaves);
        std::size_t referenceIndex() const;
        nanoseconds delaysFromReference(std::vector<Slave> const& slaves, std::vector<DcPassTiming> const& timings,
                                        std::size_t reference, std::vector<nanoseconds>& delays,
                                        std::vector<bool>& timed, std::vector<bool>& relayed) const;
        struct RingPorts
        {
            std::size_t head;
            uint8_t head_port;
            std::size_t tail;
            uint8_t tail_port;
        };
        result<RingPorts> findRingPorts();
        void measureRing(std::size_t head, uint8_t head_port);

        // Ring break handling, from sendDriftCompensation()
        void updateRingDelays();
        void watchRing();
        void applyRingCut(std::size_t cut);
        void remeasureRing(int& budget);
        void applyRingMeasurement();
        void writeRingDelays(int& budget);

        std::shared_ptr<AbstractLink> link_;
        std::vector<Slave> slaves_;

        uint8_t* iomap_read_section_{};   // pointer on read section (to write back inputs)
        uint8_t* iomap_write_section_{};  // pointer on write section (to send to the slaves)

        struct blockIO
        {
            uint8_t* iomap;     // client buffer
            uint32_t offset;    // frame offset
            int32_t  size;      // block size
            Slave*   slave;     // associated slave of this input
        };

        struct MailboxStatusEntry
        {
            uint32_t byte_offset;   // byte offset within frame data
            uint8_t  bit_position;  // bit position within that byte (0-7)
            Slave*   slave;
        };

        struct PIFrame
        {
            LogicalFrameDescription description;

            std::vector<blockIO> inputs;    // slave to master
            std::vector<blockIO> outputs;
            std::vector<MailboxStatusEntry> mailbox_read_status;
            std::vector<MailboxStatusEntry> mailbox_write_status;

            // Adjust wkc in case the slave do not have a PDO read but still answer because of the mbx check
            uint16_t mailbox_status_wkc_read_adjust{0};

            // Sum of description entry contributions, so the cyclic LRW check and the
            // segment attribution cannot drift apart
            uint16_t expected_lrw_wkc{0};

            // Outgoing payload, zeroed once at mapping time so the gaps between output
            // blocks never carry residual bytes on the wire
            std::vector<uint8_t> output_buffer;
        };
        std::vector<PIFrame> pi_frames_; // PI frame description

        nanoseconds tiny_wait{200us};
        nanoseconds big_wait{10ms};

        uint16_t irq_mask_{0};

        Slave* dc_slave_{nullptr};
        uint64_t last_ref_system_time_{0};     // reference 0x0910 from the last cyclic FRMW
        mutable bool last_ref_time_valid_{false};  // mutable: sync() consumes it (one sample, one use)

        uint64_t relay_ref_time_{0};           // reference 0x0910 read by the last answered FRMW...
        nanoseconds relay_stamp_{0};           // ...and the master time its payload was stamped with
        bool relay_valid_{false};
        struct Prefill
        {
            uint64_t sent{0};
            nanoseconds stamp{0};
        };
        std::array<Prefill, 4> dc_prefills_{};  // payload and stamp of the FRMWs in flight
        uint8_t dc_prefill_next_{0};
        nanoseconds dc_prefill_shift_{0};      // taken off the relayed time so that no delay is negative
        nanoseconds dc_prefill_shift_target_{0};  // applied once the delays it goes with are acknowledged

        std::vector<DcPassTiming> dc_forward_;  // last measurement from the nominal port
        std::vector<DcPassTiming> dc_reverse_;  // ring opened at the head, from the redundancy port; empty without a ring
        nanoseconds dc_closed_loop_{0};         // entry to EPU passage of a slave entered on port 1 with port 0 closed
        bool dc_port_left_closed_{false};       // a measurement could not reopen its port: DL control to write back
        uint16_t dc_left_closed_address_{0};
        uint16_t dc_left_closed_control_{0};

        // Working counters of the two copies of the cyclic FRMW: slaves reached from each master port.
        struct RingSplit
        {
            uint16_t from_nominal{0};
            uint16_t from_redundancy{0};
            bool operator==(RingSplit const& other) const
            {
                return (from_nominal == other.from_nominal) and (from_redundancy == other.from_redundancy);
            }
            bool operator!=(RingSplit const& other) const { return not (*this == other); }
        };
        RingSplit dc_ring_split_;                     // last FRMW answer
        bool dc_ring_split_fresh_{false};
        RingSplit dc_ring_split_previous_;            // the one before, to confirm a split that does not add up
        RingSplit dc_ring_split_applied_;
        uint16_t dc_ring_count_{0};                   // FRMW working counter on the closed ring
        RingCutLocator dc_ring_locator_;
        bool dc_ring_{false};                         // a redundancy ring, closed or open, at enableDC()
        bool dc_ring_open_{false};                    // the delay targets describe the broken ring

        enum class RingMeasure : uint8_t
        {
            IDLE,
            LATCH_MODE,
            LATCH,
            READ,
        };
        RingMeasure dc_measure_phase_{RingMeasure::IDLE};
        std::vector<bool> dc_measure_tail_;           // slaves fed by the redundancy port, empty when the cut is unknown
        bool dc_measure_mode_done_{false};            // latch mode reset on every slave
        std::vector<uint8_t> dc_measure_mode_;        // per slave: forwarding latch mode written
        bool dc_measure_latched_{false};
        uint16_t dc_latch_count_{0};                  // slaves latching the receive times in enableDC()
        int32_t dc_latch_previous_{-1};
        std::vector<Slave> dc_measure_;               // DL status and receive times of the broken ring
        std::vector<Slave> dc_measured_;              // the slaves that answered, for the bus tree
        std::vector<std::size_t> dc_measured_index_;
        std::vector<nanoseconds> dc_scratch_delays_;  // break handling buffers, sized at enableDC()
        std::vector<bool> dc_scratch_tail_;
        std::vector<bool> dc_scratch_relayed_;
        std::vector<uint8_t> dc_measure_reads_;       // per slave: answered reads (bit 0: DL status, bit 1: times)
        std::vector<uint8_t> dc_measure_attempts_;

        std::vector<nanoseconds> dc_delay_target_;    // per slave system time delay the register shall hold
        std::vector<nanoseconds> dc_delay_written_;   // per slave system time delay the slave acknowledged
        std::vector<nanoseconds> dc_delay_sent_;      // per slave system time delay of the write in flight
        std::vector<uint8_t> dc_delay_attempts_;      // writes since the target changed, given up past a bound
        std::size_t dc_delay_cursor_{0};
        uint32_t dc_ring_cycle_{0};
        bool dc_delays_pending_{false};

        MailboxStatusFMMU mailbox_status_fmmu_{MailboxStatusFMMU::NONE};

        mailbox::response::Mailbox* master_mailbox_{nullptr};
    };

    /**
     * @brief Configure a slave PDO mapping
     * @param bus           EtherCAT bus to use for SDO transfers
     * @param slave         Slave to configure
     * @param pdo_map       PDO mapping index (e.g. 0x1A00 for TxPDO, 0x1600 for RxPDO)
     * @param mapping       List of object address/bit length to map (e.g. 0x60000010)
     * @param mapping_count Number of objects in the mapping
     * @param sm_map        Sync Manager mapping index (e.g. 0x1C12 for Outputs, 0x1C13 for Inputs)
     */
    void mapPDO(Bus& bus, Slave& slave, uint16_t pdo_map, uint32_t const* mapping, uint8_t mapping_count, uint16_t sm_map);

    /// \brief Scan the bus until it shows the expected number of slaves, for slaves that boot later than the master
    /// \param bus      The bus to scan, before its init()
    /// \param expected Number of slaves to wait for
    /// \param timeout  Maximum time to wait
    /// \param period   Time between two scans
    /// \return The number of slaves of the last scan: expected on success, what the bus showed on timeout
    int32_t waitForSlaves(Bus& bus, int32_t expected, nanoseconds timeout, nanoseconds period = 100ms);
}

#endif
