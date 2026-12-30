#ifndef KICKCAT_TOOLS_KICKUI_PDO_LAYOUT_H
#define KICKCAT_TOOLS_KICKUI_PDO_LAYOUT_H

#include <cstdint>
#include <string>

#include "BusSession.h"

namespace kickcat::kickui
{
    // The slave's PDO layout. Read from the slave again when it is out of date.
    PdoScan pdoLayout(BusSession& session, Device& device);
    // Why there is no layout to show, or how far its read is. False when there is one.
    bool pdoLayoutMissing(BusSession& session, Device& device, PdoScan const& scan);

    // From the slave's SII, else the DS402 objects, else empty.
    std::string objectName(Device const& device, uint16_t index, uint8_t subindex);
}

#endif
