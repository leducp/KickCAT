#include "freedom_app.h"

#include "kickcat/kickos/SPI.h"

#include <cstdio>
#include <exception>
#include <memory>

namespace
{
    // Counters in place of the accelerometer, which this example does not read. The LED outputs are ignored.
    void data_source(void* ctx, freedom::Pdo const& io)
    {
        int16_t* tick = static_cast<int16_t*>(ctx);
        (*tick)++;

        *io.ax = *tick;
        *io.ay = static_cast<int16_t>(-*tick);
        *io.az = 1000;
        *io.mx = 0;
        *io.my = 0;
        *io.mz = 0;
    }
}

int main(int, char**)
{
    auto spi = std::make_shared<kickcat::SPI>();
    try
    {
        spi->open("/dev/spi0", 0, 0, 10000000);
    }
    catch (std::exception const& e)
    {
        printf("%s\n", e.what());
        return 1;
    }

    int16_t tick = 0;
    return freedom::app_run(spi, data_source, &tick);
}
