#include "Diagnostics.h"
#include "Error.h"

#include <unordered_map>
#include <unordered_set>
#include <queue>
#include <cstdio>
#include <cstring>
#include <stack>


namespace kickcat
{
    std::unordered_map<uint16_t, uint16_t> getTopology(std::vector<Slave>& slaves, std::size_t ring_exit)
    {
        std::unordered_map<uint16_t, uint16_t> topology;

        uint16_t last_seen = slaves.at(0).address;
        std::stack<uint16_t> branches;
        for (std::size_t i = 0; i < slaves.size(); ++i)
        {
            Slave const& slave = slaves[i];
            if ((i == ring_exit) and (not branches.empty()))
            {
                last_seen = branches.top();
                branches.pop();
            }

            int open_ports = slave.countOpenPorts();

            switch (open_ports)
            {
                case 0:
                {
                    THROW_ERROR("No open port on a slave - it should not exist in the bus");
                    break;
                }
                case 1:
                {
                    topology[slave.address] = last_seen;
                    last_seen = slave.address;
                    if (not branches.empty())
                    {
                        last_seen = branches.top();
                        branches.pop();
                    }
                    break;
                }
                case 2:
                {
                    topology[slave.address] = last_seen;
                    last_seen = slave.address;
                    break;
                }
                default:
                {
                    topology[slave.address] = last_seen;
                    last_seen = slave.address;
                    for (int port = 2; port < open_ports; ++port)
                    {
                        branches.push(slave.address);
                    }
                }
            }
        }
        return topology;
    }


    std::size_t ringExit(AbstractLink& link, std::vector<Slave> const& slaves)
    {
        // Each copy of a frame goes through its own part of the bus and counts the positions from 0: only the slaves
        // of the nominal part answer at their own position.
        std::size_t nominal  = 0;
        std::size_t answered = 0;
        for (std::size_t i = 0; i < slaves.size(); ++i)
        {
            auto process = [&, i](DatagramHeader const*, uint8_t const* data, uint16_t wkc)
            {
                uint16_t address;
                std::memcpy(&address, data, sizeof(address));
                if ((wkc == 2) or ((wkc == 1) and (address == slaves[i].address)))
                {
                    ++nominal;
                }
                answered += wkc;
                return DatagramState::OK;
            };
            link.addDatagram(Command::APRD, createAddress(0 - static_cast<uint16_t>(i), reg::STATION_ADDR), nullptr,
                             sizeof(uint16_t), process, [](DatagramState const&){});
        }
        link.processDatagrams();

        if (answered != slaves.size())
        {
            THROW_ERROR("A slave did not answer while looking for the end of the redundancy ring");
        }
        return nominal;
    }
}
