// KickOS filesystem backend: not implemented yet. The predicates throw and everything else fails so the full
// library links for KickOS; nothing on that target reads files today (EmulatedESC only needs it for the host-side
// EEPROM loaders).
#include "Error.h"
#include "OS/Filesystem.h"

// Throwing predicates: -Wmissing-noreturn is expected until a real backend lands.
#pragma GCC diagnostic ignored "-Wmissing-noreturn"

namespace kickcat::filesystem
{
    namespace
    {
        unexpected<std::error_code> notImplemented()
        {
            return unexpected{std::make_error_code(std::errc::function_not_supported)};
        }
    }

    bool exists(std::string const&)
    {
        THROW_ERROR("filesystem::exists() not implemented on KickOS");
    }

    bool isDirectory(std::string const&)
    {
        THROW_ERROR("filesystem::isDirectory() not implemented on KickOS");
    }

    result<void> createDirectory(std::string const&)
    {
        return notImplemented();
    }

    result<void> removeFile(std::string const&)
    {
        return notImplemented();
    }

    result<void> removeDirectory(std::string const&)
    {
        return notImplemented();
    }

    result<std::vector<Entry>> list(std::string const&)
    {
        return notImplemented();
    }

    result<std::vector<uint8_t>> readFile(std::string const&)
    {
        return notImplemented();
    }

    result<void> writeFile(std::string const&, void const*, std::size_t)
    {
        return notImplemented();
    }

    result<std::vector<uint8_t>> readRegularFile(std::string const&)
    {
        return notImplemented();
    }

    result<void> writeRegularFile(std::string const&, void const*, std::size_t)
    {
        return notImplemented();
    }
}
