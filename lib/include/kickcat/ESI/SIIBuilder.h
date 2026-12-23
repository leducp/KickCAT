#ifndef KICKCAT_ESI_SIIBUILDER_H
#define KICKCAT_ESI_SIIBUILDER_H

#include <cstdint>
#include <vector>

#include "kickcat/ESI/Device.h"
#include "kickcat/SIIParser.h"

namespace kickcat::ESI
{
    struct SIIOptions
    {
        // Register the order code (the device type stands in) as string #1, before the
        // device name, as in the EEPROM of many real devices. Some masters only read
        // string #1 and compare it to the ESI Type. Default: device name first.
        bool order_code_first = false;
    };

    // Compile a parsed ESI device into an SII structure (ETG.2010): identity,
    // strings, general, sync managers, FMMUs, Tx/Rx PDO mappings, and vendor
    // categories. The DC category and image/order-code strings are not synthesized.
    eeprom::SII buildSII(Device const& device, SIIOptions const& options = {});

    // buildSII(device, options).serialize(), except a raw <Eeprom><Data> image is
    // returned verbatim when the ESI shipped one.
    std::vector<uint8_t> buildEepromImage(Device const& device, SIIOptions const& options = {});
}

#endif
