// \brief KickOS has no files
#include "OS/Filesystem.h"

namespace kickcat::filesystem
{
    namespace
    {
        unexpected<std::error_code> notSupported()
        {
            return unexpected{std::make_error_code(std::errc::function_not_supported)};
        }
    }

    bool exists(std::string const&)
    {
        return false;
    }

    bool isDirectory(std::string const&)
    {
        return false;
    }

    result<void> createDirectory(std::string const&)
    {
        return notSupported();
    }

    result<void> removeFile(std::string const&)
    {
        return notSupported();
    }

    result<void> removeDirectory(std::string const&)
    {
        return notSupported();
    }

    result<std::vector<Entry>> list(std::string const&)
    {
        return notSupported();
    }

    result<std::vector<uint8_t>> readFile(std::string const&)
    {
        return notSupported();
    }

    result<void> writeFile(std::string const&, void const*, std::size_t)
    {
        return notSupported();
    }

    result<std::vector<uint8_t>> readRegularFile(std::string const&)
    {
        return notSupported();
    }

    result<void> writeRegularFile(std::string const&, void const*, std::size_t)
    {
        return notSupported();
    }
}
