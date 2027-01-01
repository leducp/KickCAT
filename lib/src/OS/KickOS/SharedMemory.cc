#include <cerrno>

#include "Error.h"
#include "OS/KickOS/ErrorCode.h"
#include "OS/SharedMemory.h"

namespace kickcat
{
    SharedMemory::SharedMemory() = default;

    SharedMemory::~SharedMemory() = default;

    void SharedMemory::open(std::string const& name, std::size_t size, void*)
    {
        // The composition declares the region (`shared`) and gives it to the task (`maps`): nothing to create here
        std::string path = name;
        if (path.rfind("/shm/", 0) != 0)
        {
            path = "/shm";
            if (name.empty() or (name.front() != '/'))
            {
                path += '/';
            }
            path += name;
        }

        int rc = kos_find_memory(path.c_str(), &fd_);
        if (rc < 0)
        {
            THROW_KICKOS_ERROR("kos_find_memory()", rc);
        }
        if (fd_.size < size)
        {
            THROW_SYSTEM_ERROR_CODE("the shared region is too small", EINVAL);
        }
        if ((fd_.flags & KOS_WINDOW_RO) != 0)
        {
            THROW_SYSTEM_ERROR_CODE("the shared region is read-only", EACCES);
        }

        size_    = size;
        address_ = fd_.address;
    }

    void SharedMemory::unlink(std::string const&)
    {
        // The composition owns the region: no name to remove.
    }
}
