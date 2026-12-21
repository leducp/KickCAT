#ifndef KICKCAT_DIAGNOSTICS_H
#define KICKCAT_DIAGNOSTICS_H

#include <system_error>
#include <type_traits>
#include <unordered_map>

#include "kickcat/Link.h"
#include "kickcat/Result.h"
#include "kickcat/Slave.h"

namespace kickcat
{
    enum class TopologyError
    {
        NO_OPEN_PORT = 1,       // a slave reports no open port
        NO_MATCHING_WIRING,     // no wiring matches the scan order and the port states
        SEARCH_EXHAUSTED,       // the search budget ran out before a wiring matched
        RECEIVE_TIMES_MISMATCH, // a link does not fit the DC receive times
    };

    char const* toString(TopologyError error);

    std::error_category const& topology_error_category();

    std::error_code make_error_code(TopologyError e);

    struct TopologyLink
    {
        uint16_t parent;        // own address when the slave is linked to the master
        uint8_t  parent_port;   // port of the parent the slave is wired to (0 when linked to the master)
        uint8_t  entry_port;    // port the frame enters the slave through
        bool     ambiguous;     // another wiring matching the scan places this link differently, or the search gave up.
                                // A slave without DC receive times is taken as entered through port 0 when that fits.
    };

    /// \brief Rebuild the bus tree from the scan order, the DL status and, for DC slaves, the DC receive times
    ///        which tell the slaves entered on a port other than 0 apart.
    ///        To be called after bus.getDLStatus() and, for the receive times, bus.fetchReceivedTimes().
    /// \return [slave address, link to its parent], or NO_OPEN_PORT, NO_MATCHING_WIRING, SEARCH_EXHAUSTED
    result<std::unordered_map<uint16_t, TopologyLink>> getTopology(std::vector<Slave> const& slaves);

    template<typename T>
    void read_address(Slave& slave, uint16_t address, T& value, std::shared_ptr<Link> link)
    {
        auto process = [address, &value](DatagramHeader const*, uint8_t const* data, uint16_t wkc)
        {
            if (wkc != 1)
            {
                return DatagramState::INVALID_WKC;
            }

            std::memcpy(&value, data, sizeof(T));
            if (sizeof(T) > 4)
            {
                printf("0x%04x -> read 0x%02lx\n", address, value);

            }
            else
            {
                printf("0x%04x -> read 0x%02x\n", address, value);
            }
            return DatagramState::OK;
        };

        link->addDatagram(Command::FPRD, createAddress(slave.address, address), nullptr, sizeof(T), process, [](DatagramState const&){});
    }
}

template<>
struct std::is_error_code_enum<kickcat::TopologyError> : std::true_type
{ };

#endif
