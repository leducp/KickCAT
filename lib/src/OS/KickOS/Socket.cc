#include <cstring>

#include <kickos/kos.h>
#include <kickos/sys/errno.h>

#include "OS/KickOS/ErrorCode.h"
#include "OS/KickOS/Socket.h"
#include "OS/Time.h"
#include "protocol.h"

namespace kickcat
{
    namespace
    {
        constexpr nanoseconds LINK_TIMEOUT        = 5s;
        constexpr nanoseconds LINK_POLLING_PERIOD = 100ms;
    }

    std::string NetworkInterface::format() const
    {
        std::string output = name;
        if (not description.empty())
        {
            output += " (" + description + ")";
        }
        return output;
    }

    std::vector<NetworkInterface> listInterfaces()
    {
        std::vector<NetworkInterface> interfaces;
        for (uint32_t i = 0; char const* name = kos_eth_name(i); ++i)
        {
            interfaces.push_back({name, ""});
        }
        return interfaces;
    }

    Socket::Socket(uint16_t depth)
        : AbstractSocket()
        , depth_(depth)
    {
    }

    void Socket::open(std::string const& ifname)
    {
        close();

        // The interrupts of the port raise a bit in the events of the task. read() sleeps until then: this thread
        // becomes the one that waits for them
        int32_t rc = kos_notify_bind(kos_grant_notify("/self/events"));
        if (rc < 0)
        {
            THROW_KICKOS_ERROR("kos_notify_bind()", rc);
        }

        event_ = kos_grant_watch(ifname.c_str());

        struct kos_eth_config config{};
        config.rx_count = depth_;
        config.tx_count = depth_;
        // The port needs an address, but EtherCAT frames are broadcast: any one does
        std::memcpy(config.mac, PRIMARY_IF_MAC, sizeof(config.mac));
        rc = kos_eth_open(&port_, ifname.c_str(), &config);
        if (rc < 0)
        {
            THROW_KICKOS_ERROR("kos_eth_open()", rc);
        }

        // The PHY negotiates from the open on, which takes seconds
        nanoseconds const deadline = now() + LINK_TIMEOUT;
        while ((not refreshLink()) and (now() < deadline))
        {
            sleep(LINK_POLLING_PERIOD);
        }
    }

    void Socket::setTimeout(nanoseconds timeout)
    {
        timeout_ = timeout;
    }

    void Socket::close() noexcept
    {
        kos_eth_close(&port_);
    }

    bool Socket::refreshLink()
    {
        struct kos_eth_link_state link{};
        return (kos_eth_link(&port_, &link) == 0) and (link.up != 0);
    }

    int32_t Socket::read(void* frame, int32_t frame_size)
    {
        kos_monotonic_t deadline = KOS_NEVER;
        if (timeout_ >= 0ns)
        {
            deadline = kos::after(timeout_);
        }

        while (true)
        {
            int32_t rc = kos_eth_receive(&port_, frame, static_cast<uint32_t>(frame_size));
            if (rc >= 0)
            {
                // The port also hears what a PC at the other end broadcasts, and Link fails on it
                if (static_cast<EthernetHeader const*>(frame)->type == ETH_ETHERCAT_TYPE)
                {
                    return rc;
                }
                continue;
            }
            if (rc != -KOS_EAGAIN)
            {
                return -toErrno(rc);
            }

            rc = kos_notify_wait(event_, deadline, nullptr);
            if (rc < 0)
            {
                return -toErrno(rc);
            }
        }
    }

    int32_t Socket::write(void const* frame, int32_t frame_size)
    {
        int32_t rc = kos_eth_send(&port_, frame, static_cast<uint32_t>(frame_size));
        if ((rc == -KOS_ENETDOWN) and refreshLink())
        {
            rc = kos_eth_send(&port_, frame, static_cast<uint32_t>(frame_size));
        }
        if (rc < 0)
        {
            return -toErrno(rc);
        }
        return rc;
    }
}
