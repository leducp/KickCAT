#ifndef KICKCAT_DIAGNOSTICS_H
#define KICKCAT_DIAGNOSTICS_H

#include <functional>
#include <optional>
#include <utility>
#include <unordered_map>
#include <vector>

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

    struct SlavePort
    {
        uint16_t address;
        uint8_t  port;
    };

    /// A broken link of the redundancy ring, as the slave on each side of it and its port facing the break
    struct RingCut
    {
        std::optional<SlavePort> nominal_side;     // none when the cable from the nominal NIC is cut
        std::optional<SlavePort> redundancy_side;  // none when the cable from the redundancy NIC is cut
    };

    /// Working counter increment of a slave processing a given datagram
    using WkcIncrement = std::function<uint16_t(Slave const&)>;

    /// +1 on every slave: e.g. a BRD of an ESC register
    uint16_t countEverySlave(Slave const& slave);

    /// +1 on the slaves with a DC unit: a FRMW of the DC system time (0x0910). The reference reads, the others write,
    /// each +1 (ESC datasheet sec. I table 7); an ESC without DC has no such register and does not count (sec. I 17.3).
    uint16_t countDCSlaves(Slave const& slave);

    /// Locates the broken link of a redundancy ring from the working counters of the two copies of a datagram. On a
    /// broken ring each copy is processed by the slaves on its side of the cut, exactly once each: its working counter
    /// is the sum of their increments.
    class RingCutLocator
    {
    public:
        using Candidates = std::pair<std::vector<RingCut>::const_iterator, std::vector<RingCut>::const_iterator>;

        RingCutLocator() = default;

        /// \param ring_topology    getTopology() of the ring, opened at the tail or closed
        /// \param head             slave wired to the nominal NIC, and its port facing it
        /// \param tail             slave wired to the redundancy NIC, and its port facing it
        RingCutLocator(std::vector<Slave> const& slaves,
                       std::unordered_map<uint16_t, TopologyLink> const& ring_topology,
                       SlavePort head, SlavePort tail, WkcIncrement const& wkc_increment);

        /// \return false when locate() finds nothing whatever the counts: a link of the topology is ambiguous, a slave
        ///         has no receive times (a wiring guessed from the scan alone), or the ends do not fit the topology
        ///         or the port descriptors
        bool usable() const;

        /// \brief Allocation free.
        /// \param reached_from_nominal     working counter of the copy sent on the nominal NIC
        /// \param reached_from_redundancy  working counter of the copy sent on the redundancy NIC
        /// \return every cut of the ring path consistent with these working counters, from the nominal NIC side to the
        ///         redundancy one; several when slaves that do not count sit between the candidates. Empty when no
        ///         single cut fits (a slave or a branch was lost, not only a ring link), except that a lost slave
        ///         adding nothing to the counter goes unnoticed (with countDCSlaves, a slave without DC).
        ///         An intact ring matches the cut of the cable from the redundancy NIC: call only on a broken ring.
        Candidates locate(uint16_t reached_from_nominal, uint16_t reached_from_redundancy) const;

    private:
        std::vector<RingCut> cuts_;         // every cut of the ring path, from the nominal NIC side
        std::vector<uint32_t> nominal_;     // working counter of the nominal copy for each cut, non-decreasing
        uint32_t total_{0};
    };

    /// \brief RingCutLocator built and queried at once.
    std::vector<RingCut> locateRingCut(std::vector<Slave> const& slaves,
                                       std::unordered_map<uint16_t, TopologyLink> const& ring_topology,
                                       SlavePort head, SlavePort tail,
                                       uint16_t reached_from_nominal, uint16_t reached_from_redundancy,
                                       WkcIncrement const& wkc_increment);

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
