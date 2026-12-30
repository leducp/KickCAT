#include "PdoLayout.h"

#include "imgui.h"

#include "Theme.h"

namespace kickcat::kickui
{
    namespace
    {
        bool hasMailbox(BusSession& session, Device const& device)
        {
            return device.has_coe and ((session.slaveAlStatus(device.index) & AL_STATE_MASK) >= State::PRE_OP);
        }
    }

    PdoScan pdoLayout(BusSession& session, Device& device)
    {
        PdoScan const scan = device.pdoScan();
        if (scan.stale and (not scan.running) and hasMailbox(session, device))
        {
            device.readPdoMapping();
        }
        return scan;
    }

    bool pdoLayoutMissing(BusSession& session, Device& device, PdoScan const& scan)
    {
        bool const readable = hasMailbox(session, device);
        if (scan.mapping.valid and not (readable and (scan.running or scan.stale)))
        {
            return false;
        }
        if (not readable)
        {
            note("The PDO mapping is read through the mailbox, which INIT does not have. Set this slave to PRE-OP.");
        }
        else if (scan.running or scan.stale)
        {
            note("Reading the PDO mapping from the slave...");
        }
        else
        {
            beginBox(Tone::bad);
            ImGui::Text("PDO mapping not read: %s", scan.mapping.error.c_str());
            endBox();
            if (button("Read again"))
            {
                device.readPdoMapping();
            }
        }
        return true;
    }

    std::string objectName(Device const& device, uint16_t index, uint8_t subindex)
    {
        auto const it = device.entry_names.find({index, subindex});
        if ((it != device.entry_names.end()) and (not it->second.empty()))
        {
            return it->second;
        }
        switch (index)
        {
            case 0x0000:
            {
                return "Padding";
            }
            case 0x603F:
            {
                return "Error code";
            }
            case 0x6040:
            {
                return "Controlword";
            }
            case 0x6041:
            {
                return "Statusword";
            }
            case 0x6060:
            {
                return "Mode of operation";
            }
            case 0x6061:
            {
                return "Mode display";
            }
            case 0x6064:
            {
                return "Position actual";
            }
            case 0x606C:
            {
                return "Velocity actual";
            }
            case 0x6071:
            {
                return "Target torque";
            }
            case 0x6077:
            {
                return "Torque actual";
            }
            case 0x607A:
            {
                return "Target position";
            }
            case 0x60FF:
            {
                return "Target velocity";
            }
            default:
            {
                return "";
            }
        }
    }
}
