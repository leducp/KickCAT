#include "kickcat/kickos/SPI.h"
#include "kickcat/OS/KickOS/ErrorCode.h"

namespace kickcat
{
    SPI::~SPI()
    {
        close();
    }

    void SPI::open(std::string const& device, uint8_t CPOL, uint8_t CPHA, uint32_t baudrate)
    {
        close();

        int32_t rc = kos_spi_bus_open(&bus_, device.c_str(), nullptr);
        if (rc < 0)
        {
            THROW_KICKOS_ERROR("kos_spi_bus_open()", rc);
        }
        device_ = device;

        CPOL_ = CPOL;
        CPHA_ = CPHA;
        setBaudRate(baudrate);
    }

    void SPI::close()
    {
        disableChipSelect();
        kos_spi_bus_close(&bus_);
    }

    void SPI::transfer(uint8_t const* data_write, uint8_t* data_read, uint32_t size)
    {
        if (size == 0)
        {
            return;
        }

        int32_t rc = kos_spi_transfer(&handle_, data_write, data_read, size, KOS_NEVER);
        if (rc < 0)
        {
            THROW_KICKOS_ERROR("kos_spi_transfer()", rc);
        }
    }

    void SPI::enableChipSelect()
    {
        int32_t rc = kos_spi_begin(&handle_, KOS_NEVER);
        if (rc < 0)
        {
            THROW_KICKOS_ERROR("kos_spi_begin()", rc);
        }
    }

    void SPI::disableChipSelect()
    {
        // Refused when the device is not selected, and transfer() has already reported any other error
        kos_spi_end(&handle_);
    }

    void SPI::setMode(uint8_t CPOL, uint8_t CPHA)
    {
        CPOL_ = CPOL;
        CPHA_ = CPHA;
        setBaudRate(baudrate_);
    }

    void SPI::setBaudRate(uint32_t baudrate)
    {
        struct kos_spi_device_config config{};
        config.hz = baudrate;
        config.cs = static_cast<uint8_t>(chipSelect_);
        if (CPOL_ != 0)
        {
            config.mode |= KOS_BUS_MODE_CPOL;
        }
        if (CPHA_ != 0)
        {
            config.mode |= KOS_BUS_MODE_CPHA;
        }

        int32_t rc = kos_spi_device_open(&handle_, &bus_, &config);
        if (rc < 0)
        {
            THROW_KICKOS_ERROR("kos_spi_device_open()", rc);
        }
        baudrate_ = handle_.hz; // what the controller can do, at most what was asked
    }
}
