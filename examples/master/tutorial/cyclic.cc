// Tutorial 3: exchange process data with a Freedom K64F board in a fixed-period loop.
//
//   tutorial_cyclic -i tap:client
//
#include <algorithm>
#include <iostream>
#include <vector>

#include <argparse/argparse.hpp>

#include "kickcat/Bus.h"
#include "kickcat/Link.h"
#include "kickcat/OS/Timer.h"
#include "kickcat/helpers.h"

using namespace kickcat;

// --8<-- [start:layout]
// The board's process data, in the order of its PDO mapping
struct Inputs
{
    int16_t accel[3];   // 0x6000 to 0x6002
    int16_t mag[3];     // 0x6003 to 0x6005
};

struct Outputs
{
    uint8_t led[3];     // 0x7000 to 0x7002: red, green, blue
};
// --8<-- [end:layout]

int main(int argc, char* argv[])
{
    argparse::ArgumentParser program("tutorial_cyclic");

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

        std::vector<uint8_t> iomap(2048);
        bus.createMapping(iomap.data(), iomap.size());

        // --8<-- [start:bind]
        auto& board = bus.slaves().at(0);
        if ((board.input.bsize != sizeof(Inputs)) or (board.output.bsize != sizeof(Outputs)))
        {
            THROW_ERROR("The first slave is not a Freedom K64F board");
        }
        auto const* in = reinterpret_cast<Inputs const*>(board.input.data);
        auto* out = reinterpret_cast<Outputs*>(board.output.data);
        // --8<-- [end:bind]

        auto ignore = [](DatagramState const&) {};
        auto exchange = [&]()
        {
            bus.processDataRead(ignore);
            bus.processDataWrite(ignore);
        };

        bus.requestState(State::SAFE_OP);
        bus.waitForState(State::SAFE_OP, 1s);

        std::fill(board.output.data, board.output.data + board.output.bsize, 0);
        exchange();

        bus.requestState(State::OPERATIONAL);
        bus.waitForState(State::OPERATIONAL, 1s, exchange);
        printf("OP reached\n");

        // --8<-- [start:loop]
        int32_t lost = 0;
        auto count_lost = [&](DatagramState const&) { ++lost; };

        Timer timer{1ms};
        timer.start();
        for (int32_t cycle = 1; cycle <= 10'000; ++cycle)
        {
            timer.wait_next_tick();

            bus.sendLogicalRead(count_lost);    // queue: read the inputs
            bus.sendLogicalWrite(count_lost);   // queue: write the outputs
            bus.finalizeDatagrams();            // send the frame
            bus.processAwaitingFrames();        // wait for it and run the callbacks

            // Your logic: light the LED of each axis whose acceleration passes a threshold
            for (int axis = 0; axis < 3; ++axis)
            {
                out->led[axis] = 0;
                if (in->accel[axis] > 10'000)
                {
                    out->led[axis] = 255;
                }
            }

            if (cycle % 1000 == 0)
            {
                printf("cycle %5d  accel %6d %6d %6d  LED %3u %3u %3u  lost %d\n",
                    cycle, in->accel[0], in->accel[1], in->accel[2],
                    out->led[0], out->led[1], out->led[2], lost);
            }
        }
        // --8<-- [end:loop]
    }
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

    return 0;
}
