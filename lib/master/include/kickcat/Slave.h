#ifndef KICKCAT_SLAVE_H
#define KICKCAT_SLAVE_H

#include <optional>
#include <sstream>
#include <string_view>
#include <vector>

#include "kickcat/Mailbox.h"
#include "kickcat/SIIParser.h"
#include "kickcat/protocol.h"

namespace kickcat
{
    struct Slave
    {
        void parseSII(uint8_t const* data, std::size_t size);

        /// \brief Point the mailbox at the standard layout, or at the bootstrap one (SII words 0x14-0x17)
        void selectMailboxLayout(bool bootstrap);

        /// \brief Human-readable slave name. Returns the SII general-category device name when present,
        ///        otherwise a fallback derived from the fixed station address (e.g. "Slave @0x1001").
        std::string name() const;

        /// \brief Slave order/type code from the SII general category (ESI Device:Type / OrderIdx).
        ///        Returns an empty string if the SII has no order string.
        std::string type() const;

        ErrorCounters const& errorCounters() const;
        int computeErrorCounters() const;

        /// \return the number of new errors since last call.
        int computeRelativeErrorCounters();

        /// \brief  Check the total number of errors since start of the slave
        /// \return True if too many errors detected since start of the slave. Return false otherwise.
        bool checkAbsoluteErrorCounters(int max_absolute_errors);

        int countOpenPorts() const;

        //---------------------- DC Helpers --------------------------//
        // Port bitmask
        static constexpr uint8_t PORT0 = (1 << 0);
        static constexpr uint8_t PORT1 = (1 << 1);
        static constexpr uint8_t PORT2 = (1 << 2);
        static constexpr uint8_t PORT3 = (1 << 3);

        bool isDCSupport() const;

        // Retrieve the timestamp of a port (for DC)
        nanoseconds portTime(uint8_t port);

        // Compute the delta time between port_a and port_b - handle the wrapping
        nanoseconds portDelta(uint8_t port_a, uint8_t port_b);

        /// \return active ports bitmap from DLStatus
        uint8_t activePorts();

        // Calculate previous active port (order: 0 - 3 - 1 - 2)
        uint8_t prevPort(uint8_t port);

        /// \return bitmap of the ports with established communication (DL status)
        uint8_t openPorts() const;

        /// \return true when the DC receive times of the open ports were latched and fetched
        bool hasReceiveTimes() const;

        /// \return the open port the frame enters through, from the receive times
        uint8_t earliestPort() const;

        /// \return the open port the frame leaves through just before reaching port, walking from entry (order 0 - 3 - 1 - 2)
        uint8_t previousOpenPort(uint8_t entry, uint8_t port) const;

        /// \return receive time of port_to minus receive time of port_from, 32-bit wrap handled
        nanoseconds receiveDelta(uint8_t port_from, uint8_t port_to) const;

        /// \return time between the frame entering through entry and its last return from a branch (0 for a leaf)
        nanoseconds receiveSpan(uint8_t entry) const;

        //-----------------------------------------------------------//

        uint16_t address{0};
        uint8_t al_status{State::INVALID};
        uint16_t al_status_code{0};

        mailbox::request::Mailbox mailbox{};
        int32_t waiting_datagram{0};  // how many datagram to process for this slave

        DLStatus dl_status{};

        eeprom::SII sii{};

        struct PIMapping
        {
            uint8_t* data{nullptr};   // buffer client to read or write back
            int32_t size{0};          // size fo the mapping (in bits)
            int32_t bsize{0};         // size of the mapping (in bytes)
            int32_t sync_manager{0};  // associated Sync manager
            uint32_t address{0};      // logical address
        };
        // set it to true to let user define the mapping, false to autodetect it
        // If set to true, user shall set input and output mapping bsize and sync_manager members.
        bool is_static_mapping{false};
        PIMapping input{};  // slave to master
        PIMapping output{};

        ErrorCounters error_counters{};
        int previous_errors_sum{0};

        ESC::Description esc{};

        // DC received time record - required to compute propagation delay
        nanoseconds dc_received_time[4]{};
        nanoseconds dc_ecat_received_time{0ns};
        nanoseconds delay = 0ns;
        nanoseconds dc_time_offset = 0ns;

        // System time difference (0x092C) from the last Bus::sendDCSyncCheck(): received system time - local copy.
        // Empty when that read failed.
        std::optional<nanoseconds> dc_time_diff{};
    };

    // Helper to find a slave by its address
    Slave* findSlaveByAddress(std::vector<Slave>& slaves, uint16_t address);
}

#endif
