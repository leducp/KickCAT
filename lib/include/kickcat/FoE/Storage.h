#ifndef KICKCAT_FOE_STORAGE_H
#define KICKCAT_FOE_STORAGE_H

#include <cstdint>
#include <memory>
#include <string_view>

#include "kickcat/Result.h"

namespace kickcat::FoE
{
    // An error of the FoE category (FoE::result) is sent to the master as is, any other one as NOT_DEFINED.

    /// \brief One FoE read: the file content, chunk by chunk. Destroyed when the transfer ends, whatever the outcome.
    class AbstractReader
    {
    public:
        virtual ~AbstractReader() = default;

        /// \return Bytes put in buffer: less than capacity means end of file
        virtual kickcat::result<uint32_t> read(uint8_t* buffer, uint32_t capacity) = 0;
    };

    /// \brief One FoE write. Destroyed without a successful commit(), the transfer failed: what was written shall be
    ///        discarded.
    class AbstractWriter
    {
    public:
        virtual ~AbstractWriter() = default;

        [[nodiscard]] virtual kickcat::result<void> write(uint8_t const* data, uint32_t size) = 0;

        /// \brief Last packet received. An error is sent to the master in place of the last ACK.
        [[nodiscard]] virtual kickcat::result<void> commit() = 0;
    };

    /// \brief What a slave serves over FoE
    class AbstractStorage
    {
    public:
        virtual ~AbstractStorage() = default;

        virtual kickcat::result<std::unique_ptr<AbstractReader>> openRead(std::string_view name, uint32_t password) = 0;
        virtual kickcat::result<std::unique_ptr<AbstractWriter>> openWrite(std::string_view name, uint32_t password) = 0;
    };
}

#endif
