#ifndef KICKCAT_FOE_PROTOCOL_H
#define KICKCAT_FOE_PROTOCOL_H

#include <system_error>

#include "kickcat/protocol.h"

namespace kickcat::FoE
{
    KICKCAT_PACKED_BEGIN
    struct Header   // ETG1000.6 chapter 5.8
    {
        uint8_t  opcode;
        uint8_t  reserved;
        uint32_t value;     // READ, WRITE: password (0: unused). DATA, ACK: packet number (ACK 0: write accepted).
                            // ERROR: error code. BUSY: done (low 16 bits) and entire (high 16 bits).
    } KICKCAT_PACKED_END;
    static_assert(sizeof(Header) == 6);

    // A mailbox of N bytes carries N - OVERHEAD bytes of file
    constexpr uint16_t OVERHEAD = sizeof(mailbox::Header) + sizeof(Header);

    namespace opcode
    {
        constexpr uint8_t READ  = 0x01;
        constexpr uint8_t WRITE = 0x02;
        constexpr uint8_t DATA  = 0x03;
        constexpr uint8_t ACK   = 0x04;
        constexpr uint8_t ERR   = 0x05;     // not ERROR: collides with a macro of the Windows API (wingdi.h)
        constexpr uint8_t BUSY  = 0x06;
    }

    namespace result    // ETG1000.6 Table 93 and ETG.1020 Table 61
    {
        enum Code : uint32_t
        {
            NOT_DEFINED           = 0x8000,
            NOT_FOUND             = 0x8001,
            ACCESS_DENIED         = 0x8002,
            DISK_FULL             = 0x8003,
            ILLEGAL               = 0x8004,
            PACKET_NUMBER_WRONG   = 0x8005,
            ALREADY_EXISTS        = 0x8006,
            NO_USER               = 0x8007,
            BOOTSTRAP_ONLY        = 0x8008,
            NOT_BOOTSTRAP         = 0x8009,
            NO_RIGHTS             = 0x800A,
            PROGRAM_ERROR         = 0x800B,
            CHECKSUM_WRONG        = 0x800C,
            FIRMWARE_DOES_NOT_FIT = 0x800D,
            NO_FILE_TO_READ       = 0x800F,
            NO_FILE_HEADER        = 0x8010,
            FLASH_PROBLEM         = 0x8011,
            FILE_INCOMPATIBLE     = 0x8012,
        };

        std::error_code make_error_code(Code code);
    }

    std::error_category const& category();

    /// \brief Map TFTP style error codes (sent without the 0x8000 offset by some devices, cf. ETG.1020 18.3)
    ///        to their FoE equivalent. Other codes are returned untouched.
    uint32_t normalizeError(uint32_t code);

    /// \brief Describe an FoE error code, or a local FoE message status (mailbox::request::MessageStatus::FOE_*)
    char const* errorToString(uint32_t code);
}

namespace std
{
    template<>
    struct is_error_code_enum<kickcat::FoE::result::Code> : true_type
    { };
}

#endif
