#ifndef KICKCAT_TOOLS_KICKUI_PROCESS_DATA_PANEL_H
#define KICKCAT_TOOLS_KICKUI_PROCESS_DATA_PANEL_H

#include <string>
#include <vector>

#include "Panel.h"
#include "BusProtocol.h"

namespace kickcat::kickui
{
    // The process data entry by entry with its live values, and the mapping of a generic slave.
    class ProcessDataPanel : public Panel
    {
    public:
        char const* title() const override { return "Process data"; }
        bool appliesTo(Device const& device) const override;
        void render(BusSession& session, Device& device) override;

    private:
        void group(char const* id, char const* title, Device const& device, std::vector<PdoEntry> const& entries,
                   std::vector<uint8_t> const& data, float width);
        void mappingCard(BusSession& session, Device& device);
        void renderMappingEditor(Device& device);
        // Load the last read-back into the editor; set_objects also adopts its PDO indices.
        bool seedFromReadback(Device& device, bool set_objects);

        // Manual PDO mapping editor state (per-device instance, so it persists).
        int                   rx_obj_      = 0x1600;
        int                   tx_obj_      = 0x1A00;
        std::vector<PdoEntry> edit_rx_;
        std::vector<PdoEntry> edit_tx_;
        bool                  seeded_      = false;  // pre-filled from the read-back once
    };
}

#endif
