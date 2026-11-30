// Tutorial 1: find the slaves on a bus and print what each one reports.
//
//   tutorial_discover -i tap:client     # against network_simulator
//   tutorial_discover -i eth0           # against real slaves
//
#include <iostream>

#include <argparse/argparse.hpp>

#include "kickcat/Bus.h"
#include "kickcat/Link.h"
#include "kickcat/helpers.h"

using namespace kickcat;

int main(int argc, char* argv[])
{
    argparse::ArgumentParser program("tutorial_discover");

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
        // --8<-- [start:connect]
        auto [nominal, redundancy] = createSockets(ifname, "");
        auto link = std::make_shared<Link>(nominal, redundancy, [](){});
        Bus bus(link);
        // --8<-- [end:connect]

        // --8<-- [start:init]
        bus.init(100ms);
        printf("Found %zu slave(s)\n", bus.slaves().size());
        // --8<-- [end:init]

        // --8<-- [start:print]
        for (auto& slave : bus.slaves())
        {
            printf("%u  %-8s  vendor 0x%08x  product 0x%08x  %s\n",
                slave.address,
                toString(bus.getCurrentState(slave)),
                slave.sii.info.vendor_id,
                slave.sii.info.product_code,
                slave.name().c_str());
        }
        // --8<-- [end:print]
    }
    catch (std::exception const& e)
    {
        std::cerr << e.what() << std::endl;
        return 1;
    }

    return 0;
}
