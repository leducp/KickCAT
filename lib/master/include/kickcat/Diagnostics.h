#ifndef KICKCAT_DIAGNOSTICS_H
#define KICKCAT_DIAGNOSTICS_H

#include <unordered_map>

#include "kickcat/Link.h"
#include "kickcat/Slave.h"

namespace kickcat
{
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
    /// \return [slave address, link to its parent]
    std::unordered_map<uint16_t, TopologyLink> getTopology(std::vector<Slave> const& slaves);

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

#endif
