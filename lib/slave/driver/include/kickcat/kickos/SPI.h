#ifndef KICKCAT_SLAVE_KICKOS_SPI_H_
#define KICKCAT_SLAVE_KICKOS_SPI_H_

#include "kickcat/AbstractSPI.h"

#include <kickos/driver/spi.h>
#include <string>

namespace kickcat
{
    /// One device on a SPI bus of the board, which the calling task drives itself.
    /// The composition gives the task the bus controller and the GPIO port of the chip select.
    /// The chip select (setChipSelect(), before open()) is a place in the board's list for that bus.
    class SPI final : public AbstractSPI
    {
    public:
        SPI() = default;
        virtual ~SPI();

        /// \param  device  name of the bus, for example "/dev/spi0"
        void open(std::string const& device, uint8_t CPOL, uint8_t CPHA, uint32_t baudrate) override;
        void close() override;

        void transfer(uint8_t const* data_write, uint8_t* data_read, uint32_t size) override;

        void enableChipSelect() override;
        void disableChipSelect() override;

        void setMode(uint8_t CPOL, uint8_t CPHA) override;
        void setBaudRate(uint32_t baudrate) override;

    private:
        struct kos_spi_bus bus_{};
        struct kos_spi_device handle_{};
    };
}

#endif
