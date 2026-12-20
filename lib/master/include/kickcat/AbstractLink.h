#ifndef KICKCAT_ABSTRACT_LINK_H
#define KICKCAT_ABSTRACT_LINK_H

#include <cstdint>
#include <cstring>
#include <functional>
#include <vector>

#include "kickcat/Frame.h"

namespace kickcat
{
    /// \brief Payload layout of a mapped logical frame, keyed by its logical address.
    /// \details Required to splice the two redundancy copies of an LRW datagram: inputs and
    ///          outputs share logical addresses, so the copies cannot be merged from the
    ///          command alone.
    struct LogicalFrameDescription
    {
        uint32_t address{0};        // logical address
        int32_t  logical_size{0};   // full logical address range (PDO + mailbox status bits)
        int32_t  pdo_size{0};       // process data only

        // Per-slave LRW expectations in bus position order, to attribute each slave to a
        // ring segment from the per-copy working counters when redundancy splices a frame
        struct Entry
        {
            uint16_t contribution{0};  // expected wkc contribution of this slave on LRW
            int32_t  input_offset{-1}; // frame offset of its input block, -1 when none
            int32_t  input_size{0};
        };
        std::vector<Entry> entries;
    };

    /// \brief Abstract interface for the EtherCAT link layer.
    /// \details The link layer is responsible for sending and receiving EtherCAT frames on the wire.
    ///          It provides two communication modes:
    ///          - Synchronous: writeThenRead() sends a frame and blocks until the response is received.
    ///          - Asynchronous: addDatagram() queues datagrams with associated callbacks, then
    ///            processDatagrams() sends them all and dispatches the responses through the callbacks.
    class AbstractLink
    {
    public:
        virtual ~AbstractLink() = default;

        /// \brief Send a frame on the wire and wait for the response (synchronous).
        /// \param frame Frame to send - modified in place with the response data.
        virtual void writeThenRead(Frame& frame) = 0;

        /// \brief Queue a datagram to be sent on the next processDatagrams() call.
        /// \param command   EtherCAT command (e.g. BRD, FPRD, FPWR, LRD, LWR, LRW).
        /// \param address   Slave address (auto-increment, configured, or logical depending on command).
        /// \param data      Pointer to the data payload to send.
        /// \param data_size Size of the data payload in bytes.
        /// \param process   Callback invoked on response: returns the resulting datagram state.
        /// \param error     Callback invoked when the datagram was lost or its processing failed.
        virtual void addDatagram(enum Command command, uint32_t address, void const* data, uint16_t data_size,
                                 std::function<DatagramState(DatagramHeader const*, uint8_t const* data, uint16_t wkc)> const& process,
                                 std::function<void(DatagramState const& state)> const& error) = 0;

        /// \brief Provide the layout of the mapped logical frames, replacing any previous one.
        /// \details Links without redundancy support ignore it.
        virtual void setLogicalMapping(std::vector<LogicalFrameDescription> const&) {}

        /// \brief Convenience overload: queue a datagram with a typed payload.
        template<typename T>
        void addDatagram(enum Command command, uint32_t address, T const& data,
                         std::function<DatagramState(DatagramHeader const*, uint8_t const* data, uint16_t wkc)> const& process,
                         std::function<void(DatagramState const& state)> const& error)
        {
            addDatagram(command, address, &data, sizeof(data), process, error);
        }

        /// \brief Flush any remaining queued datagrams onto the wire.
        virtual void finalizeDatagrams() = 0;

        /// \brief Send all queued datagrams, read responses, and invoke callbacks.
        virtual void processDatagrams() = 0;

        /// \brief Set the read timeout for the underlying sockets.
        virtual void setTimeout(nanoseconds const& timeout) = 0;

        /// \brief Check if redundancy is needed to handle the current bus. If yes it means to system is already degraded.
        virtual void checkRedundancyNeeded() = 0;

        /// \brief In a datagram callback: the working counter of the copy sent on the nominal port, -1 when that copy
        ///        did not come back. With the total, it tells how many slaves each side of a broken ring holds.
        virtual int32_t nominalCopyWkc() const { return -1; }

        /// \brief Datagrams that can still be added before the next processDatagrams().
        virtual int freeDatagramSlots() const { return 255; }

        /// \brief True when the last frame back crossed over to the other port: the ring is closed. A frame back on
        ///        the port it was sent from means the ring is open. Links without redundancy support never see a ring.
        virtual bool isRingClosed() const { return false; }

        /// \brief Register a callback to be called when an EtherCAT IRQ event is detected.
        virtual void attachEcatEventCallback(enum EcatEvent event, std::function<void()> callback) = 0;
    };

    /// \brief Read size bytes at reg_address of the slave at slave_address (FPRD), waiting for the answer.
    /// \details Throws unless exactly one slave answered.
    void readRegister(AbstractLink& link, uint16_t slave_address, uint16_t reg_address, void* value, uint16_t size);

    /// \brief Write size bytes at reg_address of the slave at slave_address (FPWR), waiting for the answer.
    /// \details Throws unless exactly one slave answered.
    void writeRegister(AbstractLink& link, uint16_t slave_address, uint16_t reg_address, void const* value, uint16_t size);

    template<typename T>
    void readRegister(AbstractLink& link, uint16_t slave_address, uint16_t reg_address, T& value)
    {
        readRegister(link, slave_address, reg_address, &value, sizeof(T));
    }

    template<typename T>
    void writeRegister(AbstractLink& link, uint16_t slave_address, uint16_t reg_address, T const& value)
    {
        writeRegister(link, slave_address, reg_address, &value, sizeof(T));
    }
}

#endif
