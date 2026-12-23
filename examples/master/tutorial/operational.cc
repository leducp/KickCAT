// Tutorial 2: map the process data and bring every slave to OP.
//
//   tutorial_operational -i tap:client
//
#include <algorithm>
#include <iostream>
#include <vector>

#include <argparse/argparse.hpp>

#include "kickcat/Bus.h"
#include "kickcat/Link.h"
#include "kickcat/helpers.h"

using namespace kickcat;

int main(int argc, char* argv[])
{
    argparse::ArgumentParser program("tutorial_operational");

    std::string ifname;
    program.add_argument("-i", "--interface")
        .help("network interface, or tap:client to reach network_simulator")
        .required()
        .store_into(ifname);

    try
    {
        program.parse_args(argc, argv);
    }
    catch (std::exception const& e)
    {
        std::cerr << e.what() << std::endl << program;
        return 1;
    }

    try
    {
        auto [nominal, redundancy] = createSockets(ifname, "");
        auto link = std::make_shared<Link>(nominal, redundancy, [](){});
        Bus bus(link);

        bus.init(100ms);
        printf("Found %zu slave(s)\n", bus.slaves().size());

        // --8<-- [start:mapping]
        std::vector<uint8_t> iomap(2048);
        bus.createMapping(iomap.data(), iomap.size());

        for (auto& slave : bus.slaves())
        {
            printf("%u  inputs %d byte(s), outputs %d byte(s)\n",
                slave.address, slave.input.bsize, slave.output.bsize);
        }
        // --8<-- [end:mapping]

        // --8<-- [start:exchange]
        // During startup a lost frame is not fatal: the next call sends the data again.
        auto ignore = [](DatagramState const&) {};
        auto exchange = [&]()
        {
            bus.processDataRead(ignore);
            bus.processDataWrite(ignore);
        };
        // --8<-- [end:exchange]

        // --8<-- [start:safe_op]
        bus.requestState(State::SAFE_OP);
        bus.waitForState(State::SAFE_OP, 1s);
        printf("SAFE-OP reached\n");
        // --8<-- [end:safe_op]

        // --8<-- [start:op]
        for (auto& slave : bus.slaves())
        {
            std::fill(slave.output.data, slave.output.data + slave.output.bsize, 0);
        }
        exchange();

        bus.requestState(State::OPERATIONAL);
        bus.waitForState(State::OPERATIONAL, 1s, exchange);
        printf("OP reached\n");
        // --8<-- [end:op]
    }
    // --8<-- [start:errors]
    catch (ErrorAL const& e)
    {
        std::cerr << e.what() << ": " << ALStatus_to_string(e.code()) << std::endl;
        return 1;
    }
    catch (std::exception const& e)
    {
        std::cerr << e.what() << std::endl;
        return 1;
    }
    // --8<-- [end:errors]

    return 0;
}
