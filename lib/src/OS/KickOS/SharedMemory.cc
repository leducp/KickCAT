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
        fd_ = kos_grant_mem(name.c_str());
        if (kos_window_addr(fd_) == nullptr)
        {
            std::string path = "/shm";
            if (name.empty() or (name.front() != '/'))
            {
                path += '/';
            }
            path += name;
            fd_ = kos_grant_mem(path.c_str());
        }
        if (kos_window_addr(fd_) == nullptr)
        {
            THROW_SYSTEM_ERROR_CODE("kos_grant_mem()", ENOENT);
        }

        if (kos_window_size(fd_) < size)
        {
            THROW_SYSTEM_ERROR_CODE("the shared region is too small", EINVAL);
        }

        struct kos_window window;
        int rc = kos_window_get(kos_window_index(fd_), &window);
        if (rc < 0)
        {
            THROW_KICKOS_ERROR("kos_window_get()", rc);
        }
        if ((window.flags & KOS_WINDOW_RO) != 0)
        {
            THROW_SYSTEM_ERROR_CODE("the shared region is read-only", EACCES);
        }

        size_    = size;
        address_ = kos_window_addr(fd_);
    }

    void SharedMemory::unlink(std::string const&)
    {
        // The composition owns the region: no name to remove.
    }
}
