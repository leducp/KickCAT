#ifndef KICKCAT_KICKOS_SOCKET_H
#define KICKCAT_KICKOS_SOCKET_H

#include "kickcat/AbstractSocket.h"

#include <kickos/driver/eth.h>

namespace kickcat
{
    /// Raw EtherCAT frames over an Ethernet port of the board, which the calling task drives itself.
    /// The composition gives the task the port's device, its DMA memory, and the port in `watches`.
    /// The thread that opens the socket is the one that reads it.
    class Socket final : public AbstractSocket
    {
    public:
        /// \param  depth  frames of each ring: at least those that a cycle sends
        Socket(uint16_t depth = 8);
        virtual ~Socket()
        {
            close();
        }

        /// Wait up to 5 seconds for the link. Without one the socket is open: write() fails until the link comes up.
        /// \param  ifname  name of the port, for example "/dev/eth0", as the composition writes it in `watches`
        void open(std::string const& ifname) override;
        void setTimeout(nanoseconds timeout) override;
        void close() noexcept override;
        int32_t read(void* frame, int32_t frame_size) override;
        int32_t write(void const* frame, int32_t frame_size) override;

    private:
        /// Ask the PHY for the link. The port moves nothing until this finds the link up.
        /// \return true if the link is up
        bool refreshLink();

        struct kos_eth port_{};
        uint32_t event_{0}; // what the port raises in /self/events
        uint16_t depth_;
        nanoseconds timeout_{0};
    };
}

#endif
