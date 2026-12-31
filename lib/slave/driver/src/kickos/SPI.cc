#include "kickcat/kickos/SPI.h"
#include "kickcat/OS/KickOS/ErrorCode.h"

#include <algorithm>
#include <cstring>

#include <kickos/kos.h>

namespace kickcat
{
    SPI::~SPI()
    {
        close();
    }

    void SPI::open(std::string const& device, uint8_t CPOL, uint8_t CPHA, uint32_t baudrate)
    {
        close();

        int32_t rc;
        struct kos_spi_bus_config config{};
        config.events = kos_grant_watch(device.c_str()); // 0 where the driver of the bus polls
        if (config.events != 0)
        {
            // This thread becomes the one that waits for the interrupts of the bus
            rc = kos_notify_bind(kos_grant_notify("/init/events"));
            if (rc < 0)
            {
                THROW_KICKOS_ERROR("kos_notify_bind()", rc);
            }
        }

        rc = kos_spi_bus_open(&bus_, device.c_str(), &config);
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
        // KickOS transfers in place
        uint8_t buffer[KOS_SPI_XFER_MAX];

        uint32_t done = 0;
        while (done < size)
        {
            uint32_t const len = std::min<uint32_t>(size - done, sizeof(buffer));
            if (data_write == nullptr)
            {
                std::memset(buffer, 0, len);
            }
            else
            {
                std::memcpy(buffer, data_write + done, len);
            }

            struct kos_bus_seg const segment{static_cast<uint16_t>(len), 0, 0};
            int32_t rc = kos_spi_transfer(&handle_, &segment, 1, buffer, len);
            if (rc < 0)
            {
                THROW_KICKOS_ERROR("kos_spi_transfer()", rc);
            }

            if (data_read != nullptr)
            {
                std::memcpy(data_read + done, buffer, len);
            }
            done += len;
        }
    }

    void SPI::enableChipSelect()
    {
        // KickOS wants a deadline. Nobody else waits for this bus: take the longest one.
        int32_t rc = kos_spi_begin(&handle_, kos::after(std::chrono::milliseconds{KOS_SPI_DEADLINE_MAX_MS}));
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
        baudrate_ = static_cast<uint32_t>(rc); // what the controller can do, at most what was asked
    }
}
