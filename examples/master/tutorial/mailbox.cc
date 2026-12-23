// Tutorial 4: read CoE objects over the mailbox, before and during the cyclic loop.
//
//   tutorial_mailbox -i tap:client
//
#include <algorithm>
#include <iostream>
#include <vector>

#include <argparse/argparse.hpp>

#include "kickcat/Bus.h"
#include "kickcat/CoE/protocol.h"
#include "kickcat/Link.h"
#include "kickcat/MailboxSequencer.h"
#include "kickcat/OS/Timer.h"
#include "kickcat/helpers.h"

using namespace kickcat;

int main(int argc, char* argv[])
{
    argparse::ArgumentParser program("tutorial_mailbox");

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
        auto& board = bus.slaves().at(0);

        // --8<-- [start:read]
        uint16_t pdo = 0;
        uint32_t size = sizeof(pdo);
        bus.readSDO(board, 0x1C13, 1, Bus::Access::PARTIAL, &pdo, &size);
        printf("0x1C13:01  inputs use PDO 0x%04x\n", pdo);
        // --8<-- [end:read]

        // --8<-- [start:mapping]
        uint32_t entries[16] = {};
        size = sizeof(entries);
        bus.readSDO(board, pdo, 1, Bus::Access::EMULATE_COMPLETE, entries, &size);
        printf("0x%04x     maps", pdo);
        for (uint32_t i = 0; i < size / sizeof(uint32_t); ++i)
        {
            uint16_t index = entries[i] >> 16;
            uint8_t subindex = (entries[i] >> 8) & 0xFF;
            uint8_t bits = entries[i] & 0xFF;
            printf(" 0x%04x:%02x/%u", index, subindex, bits);
        }
        printf("\n");
        // --8<-- [end:mapping]

        // --8<-- [start:abort]
        try
        {
            int16_t value = 0;
            bus.writeSDO(board, 0x6000, 0, Bus::Access::PARTIAL, &value, sizeof(value));
        }
        catch (ErrorCoE const& e)
        {
            printf("0x6000:00  write refused: %s\n", CoE::SDO::abort_to_str(e.code()));
        }
        // --8<-- [end:abort]

        std::vector<uint8_t> iomap(2048);
        bus.createMapping(iomap.data(), iomap.size());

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

        // --8<-- [start:async]
        uint32_t serial = 0;
        uint32_t serial_size = sizeof(serial);
        auto sdo = board.mailbox.createSDO(0x1018, 4, false, CoE::SDO::request::UPLOAD,
                                           &serial, &serial_size, 100ms);
        MailboxSequencer sequencer(bus);
        // --8<-- [end:async]

        int32_t lost = 0;
        auto count_lost = [&](DatagramState const&) { ++lost; };

        Timer timer{1ms};
        timer.start();
        // --8<-- [start:loop]
        for (int32_t cycle = 1; cycle <= 1000; ++cycle)
        {
            timer.wait_next_tick();

            bus.sendLogicalRead(count_lost);
            bus.sendLogicalWrite(count_lost);
            sequencer.step(count_lost);     // one mailbox step per cycle
            bus.finalizeDatagrams();
            bus.processAwaitingFrames();

            if (sdo and (sdo->status() != mailbox::request::MessageStatus::RUNNING))
            {
                if (sdo->status() == mailbox::request::MessageStatus::SUCCESS)
                {
                    printf("cycle %4d  0x1018:04  serial number 0x%08x\n", cycle, serial);
                }
                else
                {
                    printf("cycle %4d  0x1018:04  failed with status 0x%x\n", cycle, sdo->status());
                }
                sdo.reset();
            }
        }
        // --8<-- [end:loop]
        printf("1000 cycles done, %d datagram(s) lost\n", lost);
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
