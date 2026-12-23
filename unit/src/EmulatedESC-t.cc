#include <gtest/gtest.h>

#include <cstdlib>
#include <cstring>

#include "kickcat/ESC/EmulatedESC.h"
#include "kickcat/Error.h"
#include "kickcat/LoopbackSocket.h"
#include "kickcat/SIIParser.h"

using namespace kickcat;

TEST(EmulatedESC, init)
{
    EmulatedESC esc;
    ASSERT_EQ(esc.init(), 0);
}

TEST(EmulatedESC, missing_eeprom_file_throws_a_kickcat_error)
{
    EXPECT_THROW(EmulatedESC{"no_such_eeprom.bin"}, Error);

    EmulatedESC esc;
    EXPECT_THROW(esc.loadEeprom(std::string{"no_such_eeprom.bin"}), Error);
}

TEST(EmulatedESC, pdi_read_write_registers)
{
    EmulatedESC esc;

    uint64_t const payload = 0xCAFE0000DECA0000;

    // Test that the PDI can read/write any address below 0x1000
    for (uint16_t address = 0; address < 0x1000; address += sizeof(uint64_t))
    {
        uint64_t read_test;

        ASSERT_EQ(esc.read(address, &read_test, sizeof(uint64_t)), sizeof(uint64_t));
        ASSERT_NE(read_test, payload);

        ASSERT_EQ(esc.write(address, &payload, sizeof(uint64_t)), sizeof(uint64_t));

        ASSERT_EQ(esc.read(address, &read_test, sizeof(uint64_t)), sizeof(uint64_t));
        ASSERT_EQ(read_test, payload);
    }
}


TEST(EmulatedESC, pdi_read_write_ram_no_sm)
{
    EmulatedESC esc;

    uint64_t const payload = 0xCAFE0000DECA0000;

    // Test that the PDI cannot read/write any address after 0x1000 if no SM initialized
    for (uint16_t address = 0x1000; address < 0xF000; address += sizeof(uint64_t))
    {
        uint64_t read_test = 0;

        ASSERT_EQ(esc.read(address, &read_test, sizeof(uint64_t)), -EACCES);
        ASSERT_NE(read_test, payload);

        ASSERT_EQ(esc.write(address, &payload, sizeof(uint64_t)), -EACCES);

        ASSERT_EQ(esc.read(address, &read_test, sizeof(uint64_t)), -EACCES);
        ASSERT_NE(read_test, payload);
    }
}

TEST(EmulatedESC, ecat_aprd_apwr_registers)
{
    EmulatedESC esc;

    uint64_t payload = 0xCAFE0000DECA0000;
    DatagramHeader header{Command::APRD, 0, 0, sizeof(uint64_t), 0, 0, 0, 0};

    // Test that the ECAT APxx can read/write any address below 0x1000
    for (uint16_t address = 0; address < 0x1000; address += sizeof(uint64_t))
    {
        if (address == reg::DC_SYSTEM_TIME)
        {
            continue;   // live register: ECAT reads return the local copy of the system time
        }
        if ((address >= reg::DC_RECEIVED_TIME) and (address < reg::DC_SYSTEM_TIME))
        {
            continue;   // receive times: ECAT writes latch, their data is discarded
        }
        if (address == reg::ESC_FEATURES)
        {
            continue;   // overwriting the features would remove the DC registers
        }

        uint64_t read_test = 0;
        uint16_t wkc = 0;

        header.command = Command::APRD;
        header.address = createAddress(0, address);
        esc.processDatagram(&header, &read_test, &wkc);
        ASSERT_EQ(wkc, 1);
        ASSERT_EQ(header.address, createAddress(1, address)); // +1 on address position for each ESC processing
        ASSERT_NE(read_test, payload);

        header.command = Command::APWR;
        header.address = createAddress(0, address);
        esc.processDatagram(&header, &payload, &wkc);
        ASSERT_EQ(wkc, 2);
        ASSERT_EQ(header.address, createAddress(1, address)); // +1 on address position for each ESC processing

        read_test = 0xDEAD0000BEEF0000;
        header.command = Command::APRW;
        header.address = createAddress(0, address);
        esc.processDatagram(&header, &read_test, &wkc);
        ASSERT_EQ(wkc, 5);
        ASSERT_EQ(header.address, createAddress(1, address)); // +1 on address position for each ESC processing
        ASSERT_EQ(read_test, payload);

        header.command = Command::APRD;
        header.address = createAddress(0, address);
        esc.processDatagram(&header, &read_test, &wkc);
        ASSERT_EQ(wkc, 6);
        ASSERT_EQ(header.address, createAddress(1, address)); // +1 on address position for each ESC processing
        ASSERT_EQ(read_test, 0xDEAD0000BEEF0000);
    }
}

TEST(EmulatedESC, ecat_fprd_fpwr_registers)
{
    EmulatedESC esc;

    uint16_t slave_address = 0x1000;
    uint16_t wkc = 0;
    DatagramHeader header{Command::APWR, 0, 0, sizeof(uint16_t), 0, 0, 0, 0};

    header.address = createAddress(0, reg::STATION_ADDR);
    esc.processDatagram(&header, &slave_address, &wkc);
    ASSERT_EQ(wkc, 1);

    // Test that the ECAT FPxx can read/write any address below 0x1000 when addressed
    // Note that we skip the first 0x0020 area to avoid messing with the station address
    uint64_t payload = 0xCAFE0000DECA0000;
    for (uint16_t address = 0x0020; address < 0x1000; address += sizeof(uint64_t))
    {
        if (address == reg::DC_SYSTEM_TIME)
        {
            continue;   // live register: ECAT reads return the local copy of the system time
        }
        if ((address >= reg::DC_RECEIVED_TIME) and (address < reg::DC_SYSTEM_TIME))
        {
            continue;   // receive times: ECAT writes latch, their data is discarded
        }

        header.address = createAddress(slave_address, address);
        header.len = sizeof(uint64_t);
        uint64_t read_test = 0;
        wkc = 0;

        header.command = Command::FPRD;
        esc.processDatagram(&header, &read_test, &wkc);
        ASSERT_EQ(wkc, 1);
        ASSERT_NE(read_test, payload);

        header.command = Command::FPWR;
        esc.processDatagram(&header, &payload, &wkc);
        ASSERT_EQ(wkc, 2);

        read_test = 0xDEAD0000BEEF0000;
        header.command = Command::FPRW;
        esc.processDatagram(&header, &read_test, &wkc);
        ASSERT_EQ(wkc, 5);
        ASSERT_EQ(read_test, payload);

        header.command = Command::FPRD;
        esc.processDatagram(&header, &read_test, &wkc);
        ASSERT_EQ(wkc, 6);
        ASSERT_EQ(read_test, 0xDEAD0000BEEF0000);
    }
}

TEST(EmulatedESC, ecat_apxx_fpxx_not_addressed)
{
    EmulatedESC esc;
    DatagramHeader header{Command::APRD, 0, 0, sizeof(uint64_t), 0, 0, 0, 0};

    // Test that the ECAT APxx and FPxx does nothing when the esc is not addressed
    uint16_t const address = reg::SYNC_MANAGER;
    uint64_t read_test = 0;
    uint16_t wkc = 0;
    header.address = createAddress(1, address);

    header.command = Command::APRD;
    esc.processDatagram(&header, &read_test, &wkc);
    ASSERT_EQ(wkc, 0);
    ASSERT_EQ(header.address, createAddress(2, address));

    header.command = Command::APWR;
    esc.processDatagram(&header, &read_test, &wkc);
    ASSERT_EQ(wkc, 0);
    ASSERT_EQ(header.address, createAddress(3, address));

    header.command = Command::APRW;
    esc.processDatagram(&header, &read_test, &wkc);
    ASSERT_EQ(wkc, 0);
    ASSERT_EQ(header.address, createAddress(4, address));

    header.command = Command::FPRD;
    esc.processDatagram(&header, &read_test, &wkc);
    ASSERT_EQ(wkc, 0);
    ASSERT_EQ(header.address, createAddress(4, address));

    header.command = Command::FPWR;
    esc.processDatagram(&header, &read_test, &wkc);
    ASSERT_EQ(wkc, 0);
    ASSERT_EQ(header.address, createAddress(4, address));

    header.command = Command::FPRW;
    esc.processDatagram(&header, &read_test, &wkc);
    ASSERT_EQ(wkc, 0);
    ASSERT_EQ(header.address, createAddress(4, address));
}

TEST(EmulatedESC, ecat_bxx_registers)
{
    EmulatedESC esc;

    uint64_t payload = 0xCAFE0000DECA0000;
    DatagramHeader header{Command::BRD, 0, 0, sizeof(uint64_t), 0, 0, 0, 0};

    // Test that the ECAT Bxx can read/write any address below 0x1000.
    // ETG.1000.4: broadcast reads OR the memory into the frame and every
    // broadcast command increments ADP.
    for (uint16_t address = 0; address < 0x1000; address += sizeof(uint64_t))
    {
        if (address == reg::DC_SYSTEM_TIME)
        {
            continue;   // live register: ECAT reads return the local copy of the system time
        }
        if ((address >= reg::DC_RECEIVED_TIME) and (address < reg::DC_SYSTEM_TIME))
        {
            continue;   // receive times: ECAT writes latch, their data is discarded
        }
        if (address == reg::ESC_FEATURES)
        {
            continue;   // overwriting the features would remove the DC registers
        }

        uint64_t read_test = 0;
        uint16_t wkc = 0;

        header.command = Command::BRD;
        header.address = createAddress(0, address);
        esc.processDatagram(&header, &read_test, &wkc);
        ASSERT_EQ(wkc, 1);
        ASSERT_EQ(header.address, createAddress(1, address)); // +1 on address position for each ESC processing
        ASSERT_NE(read_test, payload);

        header.command = Command::BWR;
        header.address = createAddress(0, address);
        esc.processDatagram(&header, &payload, &wkc);
        ASSERT_EQ(wkc, 2);
        ASSERT_EQ(header.address, createAddress(1, address));

        read_test = 0xDEAD0000BEEF0000;
        header.command = Command::BRW;
        header.address = createAddress(0, address);
        esc.processDatagram(&header, &read_test, &wkc);
        ASSERT_EQ(wkc, 5);
        ASSERT_EQ(header.address, createAddress(1, address));
        ASSERT_EQ(read_test, 0xDEAD0000BEEF0000 | payload);   // frame = request data OR memory

        read_test = 0;
        header.command = Command::BRD;
        header.address = createAddress(0, address);
        esc.processDatagram(&header, &read_test, &wkc);
        ASSERT_EQ(wkc, 6);
        ASSERT_EQ(header.address, createAddress(1, address));
        ASSERT_EQ(read_test, 0xDEAD0000BEEF0000);             // BRW wrote the data as received
    }
}

TEST(EmulatedESC, ecat_write_to_receive_times_discards_data)
{
    EmulatedESC esc;

    uint32_t const latched[4] = {0x11111111, 0x22222222, 0x33333333, 0x44444444};
    uint32_t payload[4] = {0xCAFEDECA, 0xCAFEDECA, 0xCAFEDECA, 0xCAFEDECA};
    DatagramHeader header{Command::BWR, 0, createAddress(0, reg::DC_RECEIVED_TIME), sizeof(payload), 0, 0, 0, 0};

    for (Command command : {Command::BWR, Command::APWR, Command::BRW, Command::APRW})
    {
        esc.write(reg::DC_RECEIVED_TIME, latched, sizeof(latched));

        uint16_t wkc = 0;
        header.command = command;
        header.address = createAddress(0, reg::DC_RECEIVED_TIME);
        esc.processDatagram(&header, payload, &wkc);
        EXPECT_NE(0, wkc);

        uint32_t ports[4];
        esc.read(reg::DC_RECEIVED_TIME, ports, sizeof(ports));
        for (int p = 0; p < 4; ++p)
        {
            EXPECT_EQ(latched[p], ports[p]);
        }
    }
}

TEST(EmulatedESC, time_loop_takes_a_delay_above_2_pow_31_as_negative)
{
    // Datasheet sec. I 9.1.3.3: the loop compares the lower 32 bits, so the delay acts modulo 2^32.
    EmulatedESC esc;
    int32_t const delay = -300;
    esc.write(reg::DC_SYSTEM_TIME_DELAY, &delay, sizeof(delay));

    nanoseconds const instant = since_ecat_epoch();
    esc.setProcessingTime(instant);
    uint64_t received = static_cast<uint64_t>(esc.localClock(instant).count() + 300);
    DatagramHeader header{Command::FPWR, 0, createAddress(0, reg::DC_SYSTEM_TIME), sizeof(received), 0, 0, 0, 0};
    uint16_t wkc = 0;
    esc.processDatagram(&header, &received, &wkc);
    esc.setProcessingTime(nanoseconds::max());

    uint32_t diff = 0;
    esc.read(reg::DC_SYSTEM_TIME_DIFF, &diff, sizeof(diff));
    EXPECT_EQ(0u, diff & 0x7FFFFFFF);
}

TEST(EmulatedESC, ecat_brd_or_merges_across_slaves)
{
    // Two slaves answering the same BRD: the master must see the OR of both
    // memories (a faulted slave's AL_STATUS bits cannot be masked by a healthy
    // slave answering later), and each slave increments ADP.
    EmulatedESC esc_faulted;
    EmulatedESC esc_healthy;

    uint16_t al_status = State::SAFE_OP | AL_STATUS_ERR_IND;
    esc_faulted.write(reg::AL_STATUS, &al_status, sizeof(al_status));
    al_status = State::OPERATIONAL;
    esc_healthy.write(reg::AL_STATUS, &al_status, sizeof(al_status));

    // Keep the device-emulation AL_STATUS mirror from overwriting the values above.
    uint16_t al_control = State::SAFE_OP | AL_STATUS_ERR_IND;
    esc_faulted.write(reg::AL_CONTROL, &al_control, sizeof(al_control));
    al_control = State::OPERATIONAL;
    esc_healthy.write(reg::AL_CONTROL, &al_control, sizeof(al_control));

    DatagramHeader header{Command::BRD, 0, createAddress(0, reg::AL_STATUS), sizeof(uint16_t), 0, 0, 0, 0};
    uint16_t read_test = 0;
    uint16_t wkc = 0;
    esc_faulted.processDatagram(&header, &read_test, &wkc);
    esc_healthy.processDatagram(&header, &read_test, &wkc);

    ASSERT_EQ(wkc, 2);
    ASSERT_EQ(header.address, createAddress(2, reg::AL_STATUS));
    ASSERT_EQ(read_test, State::SAFE_OP | State::OPERATIONAL | AL_STATUS_ERR_IND);
    ASSERT_NE(read_test & AL_STATUS_ERR_IND, 0);
}

TEST(EmulatedESC, ecat_PDOs)
{
    EmulatedESC esc;


    //Note: the PDO conf from PDI is possible here because the emulator do not implement control accesses on a per register basis (yet)
    uint8_t current = State::PRE_OP;
    esc.write(reg::AL_STATUS, &current, 1);

    uint8_t next = State::SAFE_OP;
    esc.write(reg::AL_CONTROL, &next, 1);

    fmmu::Register fmmu;
    memset(&fmmu, 0, sizeof(fmmu::Register));

    fmmu.type  = 2;                // write access
    fmmu.logical_address    = 0x2000;
    fmmu.length             = 10;
    fmmu.logical_start_bit  = 0;   // we map every bits
    fmmu.logical_stop_bit   = 0x7; // we map every bits
    fmmu.physical_address   = 0x3000;
    fmmu.physical_start_bit = 0;
    fmmu.activate           = 1;
    esc.write(reg::FMMU + 0x00, &fmmu, sizeof(fmmu::Register));

    fmmu.type  = 1;                 // read access
    fmmu.logical_address    = 0x200A;
    fmmu.length             = 10;
    fmmu.logical_start_bit  = 0;   // we map every bits
    fmmu.logical_stop_bit   = 0x7; // we map every bits
    fmmu.physical_address   = 0x300A;
    fmmu.physical_start_bit = 0;
    fmmu.activate           = 1;
    esc.write(reg::FMMU + 0x10, &fmmu, sizeof(fmmu::Register));

    // run internal logic
    DatagramHeader header{Command::BRD, 0, 0, sizeof(uint64_t), 0, 0, 0, 0};
    uint64_t read_test;
    uint16_t wkc;
    esc.processDatagram(&header, &read_test, &wkc);

    // slave -> master
    uint64_t payload = 0xCAFE0000DECA0000;
    esc.write(0x300A, &payload, sizeof(uint64_t));

    header.command = Command::LRD;
    header.address = 0x200A;
    wkc = 0;
    esc.processDatagram(&header, &read_test, &wkc);
    ASSERT_EQ(wkc, 1);
    ASSERT_EQ(read_test, payload);

    // master -> slave
    payload = 0xDEAD0000BEEF0000;

    header.command = Command::LWR;
    header.address = 0x2000;
    wkc = 0;
    esc.processDatagram(&header, &payload, &wkc);
    ASSERT_EQ(wkc, 1);

    esc.read(0x3000, &read_test, sizeof(uint64_t));
    ASSERT_EQ(read_test, payload);
}

TEST(EmulatedESC, ecat_fpxx_matches_station_alias)
{
    EmulatedESC esc;
    uint16_t wkc = 0;
    DatagramHeader header{Command::APWR, 0, 0, sizeof(uint16_t), 0, 0, 0, 0};

    uint16_t station = 0x1000;
    header.address = createAddress(0, reg::STATION_ADDR);
    esc.processDatagram(&header, &station, &wkc);

    uint16_t alias = 0xABCD;
    esc.write(reg::STATION_ALIAS, &alias, sizeof(alias));

    // Alias addressing is ignored until the master sets DL control 0x100[24].
    header.command = Command::FPRD;
    header.address = createAddress(alias, 0x0040);
    header.len = sizeof(uint64_t);
    uint64_t read_test = 0;
    wkc = 0;
    esc.processDatagram(&header, &read_test, &wkc);
    ASSERT_EQ(wkc, 0);

    // Once enabled, FPRD addressed by the station alias is answered like the station address.
    uint8_t alias_enable = 0x01;
    esc.write(reg::ESC_DL_ALIAS, &alias_enable, sizeof(alias_enable));
    header.address = createAddress(alias, 0x0040);
    wkc = 0;
    esc.processDatagram(&header, &read_test, &wkc);
    ASSERT_EQ(wkc, 1);

    // A non-matching position is still ignored.
    header.address = createAddress(0x7777, 0x0040);
    wkc = 0;
    esc.processDatagram(&header, &read_test, &wkc);
    ASSERT_EQ(wkc, 0);
}

TEST(EmulatedESC, ecat_fmmu_out_of_bounds_is_skipped)
{
    EmulatedESC esc;

    uint8_t current = State::PRE_OP;
    esc.write(reg::AL_STATUS, &current, 1);
    uint8_t next = State::SAFE_OP;
    esc.write(reg::AL_CONTROL, &next, 1);

    fmmu::Register fmmu;
    memset(&fmmu, 0, sizeof(fmmu::Register));
    fmmu.type  = 1;                 // read access
    fmmu.logical_address  = 0x2000;
    fmmu.length           = 16;
    fmmu.logical_stop_bit = 0x7;
    fmmu.physical_address = 0xFFF8;   // 0xFFF8 + 16 runs past the 0x10000 memory map
    fmmu.activate         = 1;
    esc.write(reg::FMMU + 0x00, &fmmu, sizeof(fmmu::Register));

    // Configuration must not produce an out-of-bounds pointer, and the bad FMMU
    // must not be mapped: a logical read on its address gets no working counter.
    DatagramHeader header{Command::BRD, 0, 0, sizeof(uint64_t), 0, 0, 0, 0};
    uint64_t buf = 0;
    uint16_t wkc = 0;
    esc.processDatagram(&header, &buf, &wkc);

    header.command = Command::LRD;
    header.address = 0x2000;
    wkc = 0;
    esc.processDatagram(&header, &buf, &wkc);
    ASSERT_EQ(wkc, 0);
}

TEST(EmulatedESC, ecat_fmmu_maps_register_bit)
{
    // A single-bit FMMU into register space (physical < 0x1000) is how a master maps
    // an SM mailbox-status bit into the logical image; the generic engine handles it
    // with no dedicated path.
    EmulatedESC esc;

    uint8_t current = State::PRE_OP;
    esc.write(reg::AL_STATUS, &current, 1);
    uint8_t next = State::SAFE_OP;
    esc.write(reg::AL_CONTROL, &next, 1);

    fmmu::Register fmmu;
    memset(&fmmu, 0, sizeof(fmmu::Register));
    fmmu.type  = 1;                 // read access (slave -> master)
    fmmu.logical_address    = 0x2000;
    fmmu.length             = 1;
    fmmu.logical_start_bit  = 2;    // land the bit at logical bit 2
    fmmu.logical_stop_bit   = 2;
    fmmu.physical_address   = reg::SYNC_MANAGER_1 + reg::SM_STATS;
    fmmu.physical_start_bit = 3;    // SM mailbox-full status bit
    fmmu.activate           = 1;
    esc.write(reg::FMMU + 0x00, &fmmu, sizeof(fmmu::Register));

    DatagramHeader header{Command::BRD, 0, 0, sizeof(uint64_t), 0, 0, 0, 0};
    uint64_t buf = 0;
    uint16_t wkc = 0;
    esc.processDatagram(&header, &buf, &wkc);

    // Set the source register bit, then read it through the FMMU.
    uint8_t status = 0;
    esc.read(reg::SYNC_MANAGER_1 + reg::SM_STATS, &status, 1);
    status |= (1 << 3);
    esc.write(reg::SYNC_MANAGER_1 + reg::SM_STATS, &status, 1);

    uint8_t frame = 0x00;
    header.command = Command::LRD;
    header.address = 0x2000;
    header.len     = 1;
    wkc = 0;
    esc.processDatagram(&header, &frame, &wkc);
    ASSERT_EQ(wkc, 1);
    ASSERT_EQ(frame & (1 << 2), (1 << 2));   // register bit 3 -> logical bit 2

    // Clear it and confirm the mapped bit follows.
    status &= ~(1 << 3);
    esc.write(reg::SYNC_MANAGER_1 + reg::SM_STATS, &status, 1);
    frame = 0xFF;
    header.address = 0x2000;
    wkc = 0;
    esc.processDatagram(&header, &frame, &wkc);
    ASSERT_EQ(wkc, 1);
    ASSERT_EQ(frame & (1 << 2), 0);
}

TEST(EmulatedESC, ecat_frmw_reads_reference_clock)
{
    EmulatedESC esc;
    uint16_t wkc = 0;
    DatagramHeader header{Command::APWR, 0, 0, sizeof(uint16_t), 0, 0, 0, 0};

    uint16_t station = 0x1001;
    header.address = createAddress(0, reg::STATION_ADDR);
    esc.processDatagram(&header, &station, &wkc);

    // FRMW addressed to the slave reads its DC system time (the reference clock)
    // and increments the working counter - this is what static drift compensation
    // relies on. The register is live: the read returns the local copy of the
    // system time (local clock + system time offset).
    int64_t const offset = 0x1000000000ll;
    esc.write(reg::DC_SYSTEM_TIME_OFFSET, &offset, sizeof(offset));

    uint64_t before = static_cast<uint64_t>(esc.localSystemTime().count());

    header.command = Command::FRMW;
    header.address = createAddress(station, reg::DC_SYSTEM_TIME);
    header.len = sizeof(uint64_t);
    uint64_t read_back = 0;
    wkc = 0;
    esc.processDatagram(&header, &read_back, &wkc);
    ASSERT_EQ(wkc, 1);

    uint64_t after = static_cast<uint64_t>(esc.localSystemTime().count());
    ASSERT_LE(before, read_back);   // mocked clock is strictly increasing
    ASSERT_LE(read_back, after);
}

TEST(EmulatedESC, ecat_32bit_system_time_write_compares_lower_half)
{
    EmulatedESC esc;

    // Offset to a 64-bit epoch, as a master does before a 32-bit system time distribution:
    // the register upper half still holds a stale (zero) copy.
    int64_t const offset = 0x18F35A2000000000ll;
    esc.write(reg::DC_SYSTEM_TIME_OFFSET, &offset, sizeof(offset));

    uint32_t low = static_cast<uint32_t>(esc.localSystemTime().count()) + 1000;
    uint16_t wkc = 0;
    DatagramHeader header{Command::BWR, 0, createAddress(0, reg::DC_SYSTEM_TIME), sizeof(low), 0, 0, 0, 0};
    esc.processDatagram(&header, &low, &wkc);
    ASSERT_EQ(wkc, 1);

    // Compared on 64 bits, the stale upper half would saturate the difference (~2.1s).
    uint32_t raw = 0;
    esc.read(reg::DC_SYSTEM_TIME_DIFF, &raw, sizeof(raw));
    ASSERT_LT(raw & 0x7FFFFFFF, 100'000'000u);
}

TEST(EmulatedESC, ecat_dc_always_locked_snaps_onto_received_time)
{
    EmulatedESC esc;
    esc.setDcAlwaysLocked(true);

    // Master time one second ahead: the time control loop alone would only slew a few us.
    uint64_t received = static_cast<uint64_t>(esc.localSystemTime().count()) + 1'000'000'000ull;
    uint16_t wkc = 0;
    DatagramHeader header{Command::BWR, 0, createAddress(0, reg::DC_SYSTEM_TIME), sizeof(received), 0, 0, 0, 0};
    esc.processDatagram(&header, &received, &wkc);
    ASSERT_EQ(wkc, 1);

    uint32_t raw = 0xFFFFFFFF;
    esc.read(reg::DC_SYSTEM_TIME_DIFF, &raw, sizeof(raw));
    ASSERT_EQ(raw, 0u);

    int64_t const gap = esc.localSystemTime().count() - static_cast<int64_t>(received);
    ASSERT_LT(std::abs(gap), 100'000'000);
}

TEST(EmulatedESC, ecat_eeprom_reload_reapplies_config)
{
    EmulatedESC esc;
    std::vector<uint16_t> image(128, 0);
    image[4] = 0xBEEF;                 // station alias word in the EEPROM
    esc.loadEeprom(image);

    uint16_t alias = 0;
    esc.read(reg::STATION_ALIAS, &alias, sizeof(alias));
    ASSERT_EQ(alias, 0xBEEF);

    // Corrupt the alias register; a Reload command must restore it from the EEPROM.
    uint16_t junk = 0x1234;
    esc.write(reg::STATION_ALIAS, &junk, sizeof(junk));

    uint16_t reload = eeprom::Control::RELOAD;
    esc.write(reg::EEPROM_CONTROL, &reload, sizeof(reload));

    uint16_t wkc = 0;
    DatagramHeader nop{Command::NOP, 0, 0, 0, 0, 0, 0, 0};
    esc.processDatagram(&nop, nullptr, &wkc);   // runs the internal logic -> RELOAD

    esc.read(reg::STATION_ALIAS, &alias, sizeof(alias));
    ASSERT_EQ(alias, 0xBEEF);
}

namespace
{
    // Drive the exact Bus::writeEeprom sequence: FPWR data word, then FPWR the
    // WRITE|WR_EN request until the control register no longer reports ERROR_CMD.
    bool masterWriteEepromWord(EmulatedESC& esc, uint16_t station, uint16_t address, uint16_t word)
    {
        DatagramHeader header{Command::FPWR, 0, createAddress(station, reg::EEPROM_DATA), sizeof(word), 0, 0, 0, 0};
        uint16_t wkc = 0;
        esc.processDatagram(&header, &word, &wkc);
        if (wkc != 1)
        {
            return false;
        }

        for (int retry = 0; retry < 20; ++retry)
        {
            eeprom::Request req{static_cast<uint16_t>(eeprom::Control::WRITE | eeprom::Control::WR_EN), address, 0};
            header.command = Command::FPWR;
            header.address = createAddress(station, reg::EEPROM_CONTROL);
            header.len     = sizeof(req);
            wkc = 0;
            esc.processDatagram(&header, &req, &wkc);
            if (wkc != 1)
            {
                return false;
            }

            uint16_t control = 0;
            header.command = Command::FPRD;
            header.address = createAddress(station, reg::EEPROM_CONTROL);
            header.len     = sizeof(control);
            wkc = 0;
            esc.processDatagram(&header, &control, &wkc);
            if (wkc != 1)
            {
                return false;
            }
            if (not (control & eeprom::Control::ERROR_CMD))
            {
                return true;
            }
        }
        return false;
    }

    // READ command then fetch the data register (lower 32 bits = 2 words).
    uint32_t masterReadEepromWords(EmulatedESC& esc, uint16_t station, uint16_t address)
    {
        eeprom::Request req{eeprom::Control::READ, address, 0};
        DatagramHeader header{Command::FPWR, 0, createAddress(station, reg::EEPROM_CONTROL), sizeof(req), 0, 0, 0, 0};
        uint16_t wkc = 0;
        esc.processDatagram(&header, &req, &wkc);
        EXPECT_EQ(wkc, 1);

        uint32_t data = 0;
        header.command = Command::FPRD;
        header.address = createAddress(station, reg::EEPROM_DATA);
        header.len     = sizeof(data);
        wkc = 0;
        esc.processDatagram(&header, &data, &wkc);
        EXPECT_EQ(wkc, 1);
        return data;
    }
}

TEST(EmulatedESC, ecat_eeprom_master_write_sequence)
{
    EmulatedESC esc;
    std::vector<uint16_t> image(8);
    for (size_t i = 0; i < image.size(); ++i)
    {
        image[i] = static_cast<uint16_t>(0x1100 + i);
    }
    esc.loadEeprom(image);

    uint16_t const station = 0x1234;
    uint16_t wkc = 0;
    DatagramHeader header{Command::APWR, 0, createAddress(0, reg::STATION_ADDR), sizeof(station), 0, 0, 0, 0};
    uint16_t address_payload = station;
    esc.processDatagram(&header, &address_payload, &wkc);
    ASSERT_EQ(wkc, 1);

    // Conformant master write (WRITE with WR_EN) must land in the EEPROM.
    ASSERT_TRUE(masterWriteEepromWord(esc, station, 5, 0xCAFE));
    ASSERT_TRUE(masterWriteEepromWord(esc, station, 6, 0xDECA));
    ASSERT_EQ(masterReadEepromWords(esc, station, 5), 0xDECACAFEu);

    // Writing past the loaded image must grow it (word-addressed) without
    // corrupting the heap; the word at the new end of the EEPROM is reachable.
    ASSERT_TRUE(masterWriteEepromWord(esc, station, 20, 0xBEEF));
    ASSERT_TRUE(masterWriteEepromWord(esc, station, 21, 0xDEAD));
    ASSERT_EQ(masterReadEepromWords(esc, station, 20), 0xDEADBEEFu);

    // The gap created by the resize reads as an unwritten EEPROM, not as zeros.
    ASSERT_EQ(masterReadEepromWords(esc, station, 10), 0xFFFFFFFFu);

    // A WRITE command without WR_EN is refused: error bit 14 raised, data untouched.
    uint16_t word = 0x5555;
    header.command = Command::FPWR;
    header.address = createAddress(station, reg::EEPROM_DATA);
    header.len     = sizeof(word);
    wkc = 0;
    esc.processDatagram(&header, &word, &wkc);

    eeprom::Request req{eeprom::Control::WRITE, 2, 0};
    header.address = createAddress(station, reg::EEPROM_CONTROL);
    header.len     = sizeof(req);
    esc.processDatagram(&header, &req, &wkc);

    uint16_t control = 0;
    header.command = Command::FPRD;
    header.address = createAddress(station, reg::EEPROM_CONTROL);
    header.len     = sizeof(control);
    esc.processDatagram(&header, &control, &wkc);
    ASSERT_NE(control & eeprom::Control::ERROR_WR_EN, 0);
    ASSERT_EQ(masterReadEepromWords(esc, station, 2), 0x11031102u); // image words 2 and 3 untouched
}

TEST(EmulatedESC, set_station_alias_programs_eeprom_and_register)
{
    EmulatedESC esc;
    std::vector<uint16_t> image(16, 0);
    image[0] = 0x0C08;
    image[2] = 0x1388;
    esc.loadEeprom(image);

    esc.setStationAlias(0x2345);

    uint16_t alias = 0;
    esc.read(reg::STATION_ALIAS, &alias, sizeof(alias));
    ASSERT_EQ(alias, 0x2345);

    uint16_t const station = 0x1001;
    uint16_t wkc = 0;
    DatagramHeader header{Command::APWR, 0, createAddress(0, reg::STATION_ADDR), sizeof(station), 0, 0, 0, 0};
    uint16_t address_payload = station;
    esc.processDatagram(&header, &address_payload, &wkc);
    ASSERT_EQ(wkc, 1);

    eeprom::InfoEntry info{};
    uint32_t words[4];
    for (uint16_t i = 0; i < 4; ++i)
    {
        words[i] = masterReadEepromWords(esc, station, static_cast<uint16_t>(i * 2));
    }
    std::memcpy(&info, words, sizeof(words));
    ASSERT_EQ(info.station_alias, 0x2345);
    ASSERT_EQ(info.pdi_control, 0x0C08);
    ASSERT_EQ(info.crc, eeprom::computeInfoCRC(info));

    // The alias lives in the EEPROM: a Reload restores it.
    uint16_t junk = 0;
    esc.write(reg::STATION_ALIAS, &junk, sizeof(junk));
    uint16_t reload = eeprom::Control::RELOAD;
    esc.write(reg::EEPROM_CONTROL, &reload, sizeof(reload));
    DatagramHeader nop{Command::NOP, 0, 0, 0, 0, 0, 0, 0};
    esc.processDatagram(&nop, nullptr, &wkc);
    esc.read(reg::STATION_ALIAS, &alias, sizeof(alias));
    ASSERT_EQ(alias, 0x2345);
}

TEST(LoopbackSocket, runs_frame_through_slave_and_ticks)
{
    EmulatedESC esc;
    int ticks = 0;
    LoopbackSocket sock({&esc}, [&]() { ticks++; });

    Frame frame;
    uint16_t value = 0;
    frame.addDatagram(0, Command::BRD, createAddress(0, reg::TYPE), &value, sizeof(value));
    int32_t size = frame.finalize();

    uint8_t buffer[ETH_MAX_SIZE];
    ASSERT_EQ(sock.write(frame.data(), size), size);
    ASSERT_EQ(ticks, 1);                              // slave application advanced once

    ASSERT_EQ(sock.read(buffer, sizeof(buffer)), size);  // processed frame returned once
    ASSERT_EQ(sock.read(buffer, sizeof(buffer)), 0);     // nothing pending afterwards

    // The slave answered: the working counter is incremented in the returned datagram.
    Frame response;
    std::memcpy(response.data(), buffer, size);
    auto [header, data, wkc] = response.peekDatagram();
    ASSERT_NE(header, nullptr);
    ASSERT_EQ(*wkc, 1);
}

TEST(LoopbackSocket, returns_frames_in_write_order)
{
    EmulatedESC esc;
    LoopbackSocket sock({&esc}, [](){});

    int32_t sizes[2];
    for (uint8_t index = 0; index < 2; ++index)
    {
        Frame frame;
        uint16_t value = 0;
        frame.addDatagram(index, Command::BRD, createAddress(0, reg::TYPE), &value, sizeof(value));
        sizes[index] = frame.finalize();
        ASSERT_EQ(sock.write(frame.data(), sizes[index]), sizes[index]);
    }

    for (uint8_t index = 0; index < 2; ++index)
    {
        Frame response;
        ASSERT_EQ(sock.read(response.data(), ETH_MAX_SIZE), sizes[index]);
        auto [header, data, wkc] = response.peekDatagram();
        ASSERT_NE(header, nullptr);
        ASSERT_EQ(header->index, index);
    }
    ASSERT_EQ(sock.read(nullptr, 0), 0);
}

static void configureOutputFmmuAndEnterSafeOP(EmulatedESC& esc, uint8_t fmmu_type)
{
    uint8_t pre_op = State::PRE_OP;
    esc.write(reg::AL_STATUS, &pre_op, 1);
    uint8_t safe_op = State::SAFE_OP;
    esc.write(reg::AL_CONTROL, &safe_op, 1);

    fmmu::Register fmmu;
    memset(&fmmu, 0, sizeof(fmmu::Register));
    fmmu.type             = fmmu_type;   // 2 = output (master->slave), 1 = input
    fmmu.logical_address  = 0x2000;
    fmmu.length           = 1;
    fmmu.logical_stop_bit = 0x7;
    fmmu.physical_address = 0x1000;
    fmmu.activate         = 1;
    esc.write(reg::FMMU + 0x00, &fmmu, sizeof(fmmu::Register));
}

TEST(EmulatedESC, watchdog)
{
    EmulatedESC esc;
    uint16_t wkc = 0;
    DatagramHeader header{Command::NOP, 0, 0, 0, 0, 0, 0, 0};

    // The process-data watchdog monitors outputs, so an output FMMU must be configured (and
    // the PRE_OP->SAFE_OP transition run) before it is armed.
    configureOutputFmmuAndEnterSafeOP(esc, 2);

    // Divider: (2498 + 2) * 40ns = 100us. Watchdog Time PDO: 100 * 100us = 10ms.
    uint16_t divider = 2498;
    esc.write(reg::WDG_DIVIDER, &divider, 2);
    uint16_t wdg_time = 100;
    esc.write(reg::WDG_TIME_PDO, &wdg_time, 2);

    esc.processDatagram(&header, nullptr, &wkc);  // runs configureFmmus + arms the watchdog

    uint8_t safe_op = State::SAFE_OP;             // settle AL_STATUS so configureFmmus runs only once
    esc.write(reg::AL_STATUS, &safe_op, 1);

    uint16_t status = 0;
    esc.read(reg::WDOG_STATUS, &status, 2);
    EXPECT_EQ(status & 0x01, 1);  // SPEC: bit 0 of 0x0440 is 1 if OK, 0 if expired

    // the mocked clock advances 1ms per call in unit tests; 20 cycles exceeds the 10ms window.
    for (int i = 0; i < 20; ++i)
    {
        esc.processDatagram(&header, nullptr, &wkc);
    }

    esc.read(reg::WDOG_STATUS, &status, 2);
    EXPECT_EQ(status & 0x01, 0);

    uint8_t counter = 0;
    esc.read(reg::WDOG_COUNTER_PDO, &counter, 1);
    EXPECT_GT(counter, 0);
}

TEST(EmulatedESC, watchdog_device_emulation_drops_to_safe_op_via_al_status)
{
    EmulatedESC esc;
    // Word 0 high byte is the ESC configuration: bit 0 enables device emulation.
    esc.loadEeprom(std::vector<uint16_t>{0x0104, 0, 0, 0, 0});

    uint16_t wkc = 0;
    DatagramHeader header{Command::NOP, 0, 0, 0, 0, 0, 0, 0};

    configureOutputFmmuAndEnterSafeOP(esc, 2);

    uint16_t divider = 2498;
    esc.write(reg::WDG_DIVIDER, &divider, 2);
    uint16_t wdg_time = 100;
    esc.write(reg::WDG_TIME_PDO, &wdg_time, 2);

    esc.processDatagram(&header, nullptr, &wkc);  // runs configureFmmus + arms the watchdog

    uint8_t op = State::OPERATIONAL;
    esc.write(reg::AL_CONTROL, &op, 1);
    esc.processDatagram(&header, nullptr, &wkc);  // device emulation mirrors AL_CONTROL

    uint8_t al_status = 0;
    esc.read(reg::AL_STATUS, &al_status, 1);
    ASSERT_EQ(State::OPERATIONAL, al_status);

    // the mocked clock advances 1ms per call in unit tests; 30 cycles exceed the 10ms window.
    for (int i = 0; i < 30; ++i)
    {
        esc.processDatagram(&header, nullptr, &wkc);
    }

    // The fallback is driven through AL_STATUS; AL_CONTROL (0x120) is master-owned
    // and shall never be modified by the ESC.
    esc.read(reg::AL_STATUS, &al_status, 1);
    ASSERT_EQ(State::SAFE_OP | AL_STATUS_ERR_IND, al_status);
    uint16_t al_status_code = 0;
    esc.read(reg::AL_STATUS_CODE, &al_status_code, 2);
    ASSERT_EQ(SYNC_MANAGER_WATCHDOG, al_status_code);
    uint8_t al_control = 0;
    esc.read(reg::AL_CONTROL, &al_control, 1);
    ASSERT_EQ(State::OPERATIONAL, al_control);

    // The error indication holds against the mirror until the master acks it.
    esc.processDatagram(&header, nullptr, &wkc);
    esc.read(reg::AL_STATUS, &al_status, 1);
    ASSERT_EQ(State::SAFE_OP | AL_STATUS_ERR_IND, al_status);

    uint8_t ack = State::SAFE_OP | AL_CONTROL_ERR_ACK;
    esc.write(reg::AL_CONTROL, &ack, 1);
    esc.processDatagram(&header, nullptr, &wkc);
    esc.read(reg::AL_STATUS, &al_status, 1);
    ASSERT_EQ(State::SAFE_OP, al_status);
}

TEST(EmulatedESC, watchdog_inactive_without_outputs)
{
    // An input-only terminal has no output FMMU, so the process-data watchdog never fires
    // (it monitors output delivery). Without this, every digital-input slave bounces to SAFE_OP.
    EmulatedESC esc;
    uint16_t wkc = 0;
    DatagramHeader header{Command::NOP, 0, 0, 0, 0, 0, 0, 0};

    configureOutputFmmuAndEnterSafeOP(esc, 1);  // input FMMU only

    uint16_t divider = 2498;
    esc.write(reg::WDG_DIVIDER, &divider, 2);
    uint16_t wdg_time = 100;
    esc.write(reg::WDG_TIME_PDO, &wdg_time, 2);

    for (int i = 0; i < 30; ++i)
    {
        esc.processDatagram(&header, nullptr, &wkc);
    }

    uint16_t status = 0;
    esc.read(reg::WDOG_STATUS, &status, 2);
    EXPECT_EQ(status & 0x01, 1);  // still healthy: no outputs to monitor

    uint8_t counter = 0;
    esc.read(reg::WDOG_COUNTER_PDO, &counter, 1);
    EXPECT_EQ(counter, 0);
}


TEST(EmulatedESC, ecat_access_to_dc_registers_without_dc_does_not_count)
{
    EmulatedESC esc;
    uint16_t features = 0;
    esc.read(reg::ESC_FEATURES, &features, sizeof(features));
    features = static_cast<uint16_t>(features & ~ESC::feature::DC_AVAILABLE);
    esc.write(reg::ESC_FEATURES, &features, sizeof(features));

    uint64_t data = 0;
    uint16_t wkc = 0;
    DatagramHeader header{Command::FRMW, 0, 0, sizeof(uint64_t), 0, 0, 0, 0};
    header.address = createAddress(0x1234, reg::DC_SYSTEM_TIME);
    esc.processDatagram(&header, &data, &wkc);
    EXPECT_EQ(0, wkc);

    header.command = Command::BRD;
    header.address = createAddress(0, reg::DC_ECAT_RECEIVED_TIME);
    esc.processDatagram(&header, &data, &wkc);
    EXPECT_EQ(0, wkc);

    header.address = createAddress(0, reg::DC_RECEIVED_TIME);
    esc.processDatagram(&header, &data, &wkc);
    EXPECT_EQ(1, wkc);
}

namespace
{
    void writeResetEcat(EmulatedESC& esc, uint8_t value)
    {
        uint16_t wkc = 0;
        DatagramHeader header{Command::BWR, 0, createAddress(0, reg::ESC_RESET_ECAT), sizeof(value), 0, 0, 0, 0};
        esc.processDatagram(&header, &value, &wkc);
        ASSERT_EQ(wkc, 1);
    }

    uint8_t resetEcatProgress(EmulatedESC& esc)
    {
        uint8_t progress = 0xFF;
        esc.read(reg::ESC_RESET_ECAT, &progress, sizeof(progress));
        return progress;
    }
}

TEST(EmulatedESC, ecat_reset_sequence_requests_reset)
{
    EmulatedESC esc;

    writeResetEcat(esc, 'R');
    ASSERT_EQ(resetEcatProgress(esc), 1);
    writeResetEcat(esc, 'E');
    ASSERT_EQ(resetEcatProgress(esc), 2);
    ASSERT_FALSE(esc.resetRequested());

    writeResetEcat(esc, 'S');
    ASSERT_EQ(resetEcatProgress(esc), 0);
    ASSERT_TRUE(esc.resetRequested());
}

TEST(EmulatedESC, ecat_reset_sequence_restarts_on_unexpected_byte)
{
    EmulatedESC esc;

    writeResetEcat(esc, 'R');
    writeResetEcat(esc, 'S');   // 'E' expected: the sequence restarts
    ASSERT_EQ(resetEcatProgress(esc), 0);
    writeResetEcat(esc, 'E');
    writeResetEcat(esc, 'S');
    ASSERT_FALSE(esc.resetRequested());

    for (uint8_t c : {'R', 'R', 'E', 'S'})  // the second 'R' cancels the sequence
    {
        writeResetEcat(esc, c);
    }
    ASSERT_FALSE(esc.resetRequested());

    // The sequence is an ECAT feature: PDI writes do not count.
    for (uint8_t c : {'R', 'E', 'S'})
    {
        esc.write(reg::ESC_RESET_ECAT, &c, sizeof(c));
    }
    ASSERT_FALSE(esc.resetRequested());
}

TEST(EmulatedESC, power_on_reset_drops_the_pending_loop_revert)
{
    EmulatedESC esc;
    for (uint32_t dl_control : {0x00000C00u, 0x00000002u})   // port 1 closed, then a temporary auto setting
    {
        uint16_t wkc = 0;
        DatagramHeader header{Command::BWR, 0, createAddress(0, reg::ESC_DL_CONTROL), sizeof(dl_control), 0, 0, 0, 0};
        esc.processDatagram(&header, &dl_control, &wkc);
    }
    nanoseconds const expiry = esc.loopRevertTime();
    ASSERT_NE(nanoseconds::max(), expiry);

    esc.powerOnReset();
    while (since_ecat_epoch() < expiry)
    {
    }
    EXPECT_EQ(0, esc.loopControl());
}

TEST(EmulatedESC, power_on_reset_restores_registers)
{
    constexpr uint16_t USER_RAM = 0x0F80;

    EmulatedESC esc;
    std::vector<uint16_t> image(8, 0);
    image[4] = 0xBEEF;                  // station alias word in the EEPROM
    esc.loadEeprom(image);

    // Host customization of the ESC information registers, and its user RAM content.
    uint8_t const port_desc = 0x0F;
    esc.write(reg::PORT_DESC, &port_desc, sizeof(port_desc));
    uint8_t const user = 0xA5;
    esc.write(USER_RAM, &user, sizeof(user));
    uint16_t const dl_status = 0x0230;  // owned by the network model
    esc.write(reg::ESC_DL_STATUS, &dl_status, sizeof(dl_status));

    // State set up by a master.
    uint16_t const station = 0x1001;
    esc.write(reg::STATION_ADDR, &station, sizeof(station));
    uint16_t const alias = 0x1234;
    esc.write(reg::STATION_ALIAS, &alias, sizeof(alias));
    uint32_t const dl_control = 0x01000000;
    esc.write(reg::ESC_DL_CONTROL, &dl_control, sizeof(dl_control));
    uint8_t const op = State::OPERATIONAL;
    esc.write(reg::AL_CONTROL, &op, sizeof(op));
    esc.write(reg::AL_STATUS, &op, sizeof(op));
    SyncManager::Register sm{};
    sm.start_address = 0x1000;
    sm.length        = 4;
    sm.control       = 0x64;
    sm.activate      = 1;
    esc.write(reg::SYNC_MANAGER, &sm, sizeof(sm));

    writeResetEcat(esc, 'R');
    writeResetEcat(esc, 'E');
    writeResetEcat(esc, 'S');
    ASSERT_TRUE(esc.resetRequested());

    esc.powerOnReset();
    ASSERT_FALSE(esc.resetRequested());

    uint16_t station_read = 0xFFFF;
    esc.read(reg::STATION_ADDR, &station_read, sizeof(station_read));
    ASSERT_EQ(station_read, 0);
    uint16_t alias_read = 0;
    esc.read(reg::STATION_ALIAS, &alias_read, sizeof(alias_read));
    ASSERT_EQ(alias_read, 0xBEEF);      // reloaded from the EEPROM
    uint32_t dl_control_read = 0;
    esc.read(reg::ESC_DL_CONTROL, &dl_control_read, sizeof(dl_control_read));
    ASSERT_EQ(dl_control_read, 0x00070001u);
    uint8_t al_read = 0;
    esc.read(reg::AL_CONTROL, &al_read, sizeof(al_read));
    ASSERT_EQ(al_read, State::INIT);
    esc.read(reg::AL_STATUS, &al_read, sizeof(al_read));
    ASSERT_EQ(al_read, State::INIT);
    SyncManager::Register sm_read{};
    esc.read(reg::SYNC_MANAGER, &sm_read, sizeof(sm_read));
    ASSERT_EQ(sm_read.start_address, 0);
    ASSERT_EQ(sm_read.activate, 0);

    uint8_t port_desc_read = 0;
    esc.read(reg::PORT_DESC, &port_desc_read, sizeof(port_desc_read));
    ASSERT_EQ(port_desc_read, port_desc);
    uint8_t user_read = 0;
    esc.read(USER_RAM, &user_read, sizeof(user_read));
    ASSERT_EQ(user_read, user);
    uint16_t dl_status_read = 0;
    esc.read(reg::ESC_DL_STATUS, &dl_status_read, sizeof(dl_status_read));
    ASSERT_EQ(dl_status_read, dl_status);
}

namespace
{
    void ecatWriteFmmu0(EmulatedESC& esc, fmmu::Register fmmu)
    {
        uint16_t wkc = 0;
        DatagramHeader header{Command::BWR, 0, createAddress(0, reg::FMMU), sizeof(fmmu), 0, 0, 0, 0};
        esc.processDatagram(&header, &fmmu, &wkc);
        ASSERT_EQ(wkc, 1);
    }

    fmmu::Register makeFmmu(uint8_t type, uint16_t physical_address)
    {
        fmmu::Register fmmu;
        memset(&fmmu, 0, sizeof(fmmu::Register));
        fmmu.type             = type;   // 2 = output (master->slave), 1 = input
        fmmu.logical_address  = 0x2000;
        fmmu.length           = 1;
        fmmu.logical_stop_bit = 0x7;
        fmmu.physical_address = physical_address;
        fmmu.activate         = 1;
        return fmmu;
    }

    uint16_t logicalRead(EmulatedESC& esc, uint8_t& value)
    {
        uint16_t wkc = 0;
        DatagramHeader header{Command::LRD, 0, 0x2000, sizeof(value), 0, 0, 0, 0};
        esc.processDatagram(&header, &value, &wkc);
        return wkc;
    }
}

TEST(EmulatedESC, fmmu_maps_on_register_write)
{
    constexpr uint16_t USER_RAM = 0x0F80;
    uint8_t const value = 0x5A;

    // The FMMU maps at once, in INIT, with or without a PDI application.
    for (bool device_emulation : {true, false})
    {
        EmulatedESC esc;
        if (device_emulation)
        {
            esc.loadEeprom(std::vector<uint16_t>{0x0104, 0, 0, 0, 0});
        }
        esc.write(USER_RAM, &value, sizeof(value));
        ecatWriteFmmu0(esc, makeFmmu(1, USER_RAM));

        uint8_t read_back = 0;
        ASSERT_EQ(logicalRead(esc, read_back), 1);
        ASSERT_EQ(read_back, value);
    }
}

TEST(EmulatedESC, watchdog_device_emulation_does_not_raise_pre_op)
{
    EmulatedESC esc;
    esc.loadEeprom(std::vector<uint16_t>{0x0104, 0, 0, 0, 0});

    uint16_t wkc = 0;
    DatagramHeader header{Command::NOP, 0, 0, 0, 0, 0, 0, 0};
    uint8_t const pre_op = State::PRE_OP;
    esc.write(reg::AL_CONTROL, &pre_op, sizeof(pre_op));
    esc.processDatagram(&header, nullptr, &wkc);  // device emulation mirrors AL_CONTROL

    uint8_t al_status = 0;
    esc.read(reg::AL_STATUS, &al_status, sizeof(al_status));
    ASSERT_EQ(State::PRE_OP, al_status);

    uint16_t divider = 2498;
    esc.write(reg::WDG_DIVIDER, &divider, 2);
    uint16_t wdg_time = 100;
    esc.write(reg::WDG_TIME_PDO, &wdg_time, 2);

    // Outputs mapped in PRE_OP arm the watchdog before the master sends any.
    ecatWriteFmmu0(esc, makeFmmu(2, 0x1000));

    // the mocked clock advances 1ms per call in unit tests; 30 cycles exceed the 10ms window.
    for (int i = 0; i < 30; ++i)
    {
        esc.processDatagram(&header, nullptr, &wkc);
    }

    uint16_t status = 0;
    esc.read(reg::WDOG_STATUS, &status, sizeof(status));
    ASSERT_EQ(status & 0x01, 0);  // expired

    esc.read(reg::AL_STATUS, &al_status, sizeof(al_status));
    ASSERT_EQ(State::PRE_OP, al_status);
}
