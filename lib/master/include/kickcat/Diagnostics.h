#ifndef KICKCAT_DIAGNOSTICS_H
#define KICKCAT_DIAGNOSTICS_H

#include <functional>
#include <system_error>
#include <type_traits>
#include <utility>
#include <unordered_map>
#include <vector>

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

    struct SlavePort
    {
        uint16_t address;
        uint8_t  port;
    };

    enum class RingCutError
    {
        UNCERTAIN_TOPOLOGY = 1, // an ambiguous link, a slave without receive times, ends that do not fit, or no ring measured
        NO_SINGLE_CUT,          // the working counters fit no single cut: a slave or a branch was lost, or the ring is cut twice
    };

    char const* toString(RingCutError error);

    std::error_category const& ring_cut_error_category();

    std::error_code make_error_code(RingCutError e);

    /// Locates the broken link of a redundancy ring from the working counters of the two copies of the cyclic DC FRMW
    /// of the system time (0x0910). On a broken ring each copy is processed by the slaves on its side of the cut,
    /// exactly once each: every slave with a DC unit adds 1 (ESC datasheet sec. I table 7), an ESC without DC has no
    /// such register and adds nothing (sec. I 17.3).
    class RingCutLocator
    {
    public:
        RingCutLocator() = default;

        /// \param ring_topology    getTopology() of the ring, opened at the tail or closed
        /// \param head             slave wired to the nominal NIC, and its port facing it
        /// \param tail             slave wired to the redundancy NIC, and its port facing it
        RingCutLocator(std::vector<Slave> const& slaves,
                       std::unordered_map<uint16_t, TopologyLink> const& ring_topology,
                       SlavePort head, SlavePort tail);

        /// \brief Allocation free.
        /// \param reached_from_nominal     working counter of the copy sent on the nominal NIC
        /// \param reached_from_redundancy  working counter of the copy sent on the redundancy NIC
        /// \return the index in slaves of the first slave fed by the redundancy NIC after the cut, slaves.size() when
        ///         the cable from the redundancy NIC is cut, or UNCERTAIN_TOPOLOGY, NO_SINGLE_CUT.
        ///         An intact ring matches the cut of the cable from the redundancy NIC: call only on a broken ring.
        result<std::size_t> locate(uint16_t reached_from_nominal, uint16_t reached_from_redundancy) const;

    private:
        std::vector<std::size_t> cuts_;     // first slave fed by the redundancy NIC for every cut, from the nominal side
        std::vector<uint32_t> nominal_;     // working counter of the nominal copy for each cut, increasing
        uint32_t total_{0};
    };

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

template<>
struct std::is_error_code_enum<kickcat::RingCutError> : std::true_type
{ };

#endif
