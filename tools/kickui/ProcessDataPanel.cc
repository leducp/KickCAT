#include "ProcessDataPanel.h"

#include <algorithm>
#include <cinttypes>
#include <cstdio>
#include <vector>

#include "imgui.h"

#include "BusSession.h"
#include "PdoLayout.h"
#include "Theme.h"

namespace kickcat::kickui
{
    namespace
    {
        // A value has at most 64 bits; larger entries (strings, arrays) are only shown as bytes.
        uint64_t extract(std::vector<uint8_t> const& data, std::size_t bit, uint8_t bits)
        {
            uint64_t value = 0;
            for (uint8_t i = 0; i < bits; ++i)
            {
                std::size_t const at = bit + i;
                uint64_t const one = (data[at / 8] >> (at % 8)) & 1u;
                value |= one << i;
            }
            return value;
        }

        // Editable entry table for one mapping object (0x16xx / 0x1Axx). Lets the
        // user add/remove entries (mapped object index/subindex/bit-length) and
        // pick the owning mapping object index.
        void entryEditor(char const* label, int* pdo_obj, std::vector<PdoEntry>& entries)
        {
            ImGui::PushID(label);
            muted(label);
            ImGui::SetNextItemWidth(px(120.0f));
            ImGui::InputInt("mapping object (hex)", pdo_obj, 0, 0, ImGuiInputTextFlags_CharsHexadecimal);

            int total_bits = 0;
            for (auto const& e : entries) { total_bits += e.bits; }
            ImGui::SameLine();
            ImGui::TextDisabled("total: %d bits (%d bytes)", total_bits, total_bits / 8);

            int remove = -1;
            if (ImGui::BeginTable("entries", 4,
                    ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit))
            {
                ImGui::TableSetupColumn("Object (hex)");
                ImGui::TableSetupColumn("Sub");
                ImGui::TableSetupColumn("Bits");
                ImGui::TableSetupColumn("");
                ImGui::TableHeadersRow();
                for (size_t i = 0; i < entries.size(); ++i)
                {
                    ImGui::TableNextRow();
                    ImGui::PushID(static_cast<int>(i));
                    PdoEntry& e = entries[i];
                    int idx = e.index, sub = e.sub, bits = e.bits;
                    ImGui::TableNextColumn();
                    ImGui::SetNextItemWidth(px(90.0f));
                    if (ImGui::InputInt("##idx", &idx, 0, 0, ImGuiInputTextFlags_CharsHexadecimal))
                    {
                        e.index = static_cast<uint16_t>(idx);
                    }
                    ImGui::TableNextColumn();
                    ImGui::SetNextItemWidth(px(50.0f));
                    if (ImGui::InputInt("##sub", &sub, 0, 0)) { e.sub = static_cast<uint8_t>(sub); }
                    ImGui::TableNextColumn();
                    ImGui::SetNextItemWidth(px(50.0f));
                    if (ImGui::InputInt("##bits", &bits, 0, 0)) { e.bits = static_cast<uint8_t>(bits); }
                    ImGui::TableNextColumn();
                    if (ImGui::SmallButton("X")) { remove = static_cast<int>(i); }
                    ImGui::PopID();
                }
                ImGui::EndTable();
            }
            if (remove >= 0) { entries.erase(entries.begin() + remove); }
            if (ImGui::SmallButton("+ entry")) { entries.push_back(PdoEntry{}); }
            ImGui::PopID();
        }
    }

    bool ProcessDataPanel::seedFromReadback(Device& device, bool set_objects)
    {
        PdoMapping m = device.pdoScan().mapping;
        if ((m.slave != device.index) or (not m.valid)) { return false; }
        edit_rx_ = m.rx;
        edit_tx_ = m.tx;
        if (set_objects)
        {
            if (not m.rx.empty()) { rx_obj_ = m.rx.front().pdo; }
            if (not m.tx.empty()) { tx_obj_ = m.tx.front().pdo; }
        }
        return true;
    }

    void ProcessDataPanel::renderMappingEditor(Device& device)
    {
        // Start from the slave's own layout, as soon as it is read.
        if (not seeded_)
        {
            seeded_ = seedFromReadback(device, true);
        }
        entryEditor("RxPDO (outputs / 0x1C12)", &rx_obj_, edit_rx_);
        entryEditor("TxPDO (inputs / 0x1C13)", &tx_obj_, edit_tx_);
        if (button("Use this mapping", Look::primary, nullptr, "Written to the slave over SDO on the way to SAFE-OP"))
        {
            OperateConfig cfg;
            cfg.manual_mapping = true;
            cfg.rx_pdo_map     = static_cast<uint16_t>(rx_obj_);
            cfg.tx_pdo_map     = static_cast<uint16_t>(tx_obj_);
            cfg.manual_rx      = edit_rx_;
            cfg.manual_tx      = edit_tx_;
            device.includeSlave(cfg);
        }
        ImGui::SameLine();
        if (button("Load the slave's layout"))
        {
            seedFromReadback(device, false);
        }
    }

    bool ProcessDataPanel::appliesTo(Device const& device) const
    {
        return device.has_coe or device.sii_pdo;
    }

    void ProcessDataPanel::group(char const* id, char const* title, Device const& device, std::vector<PdoEntry> const& entries,
                                 std::vector<uint8_t> const& data, float width)
    {
        beginCard(id, width);
        std::string name = title;
        std::string objects;
        uint16_t last = 0;
        for (PdoEntry const& e : entries)
        {
            if ((e.pdo != 0) and (e.pdo != last))
            {
                char text[12];
                std::snprintf(text, sizeof(text), " 0x%04X", e.pdo);
                objects += text;
                last = e.pdo;
            }
        }
        if (not objects.empty())
        {
            name += " (" + objects.substr(1) + ")";
        }
        muted(name.c_str());
        char const* source = "From the EEPROM (SII)";
        if (device.has_coe)
        {
            source = "Read from the slave (0x1C12, 0x1C13)";
        }
        note(source);
        if (entries.empty() and data.empty())
        {
            note("None.");
        }
        if ((not entries.empty()) and ImGui::BeginTable("##values", 3, ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingFixedFit))
        {
            ImGui::TableSetupColumn("Entry");
            ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthFixed, px(150.0f));
            ImGui::TableHeadersRow();
            std::size_t bit = 0;
            for (PdoEntry const& e : entries)
            {
                std::size_t const at = bit;
                bit += e.bits;
                if (e.index == 0)
                {
                    continue;   // padding
                }
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::PushFont(g_mono_font, 0.0f);
                ImGui::Text("%04X:%02X", e.index, e.sub);
                ImGui::PopFont();
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(objectName(device, e.index, e.sub).c_str());
                ImGui::TableNextColumn();
                ImGui::PushFont(g_mono_font, 0.0f);
                if ((e.bits > 64) or (e.bits == 0) or (at + e.bits > data.size() * 8))
                {
                    muted("-");
                }
                else
                {
                    uint64_t const value = extract(data, at, e.bits);
                    int64_t as_signed = static_cast<int64_t>(value);
                    if ((e.bits < 64) and ((value >> (e.bits - 1)) & 1u))
                    {
                        as_signed = static_cast<int64_t>(value | (~uint64_t{0} << e.bits));
                    }
                    ImGui::Text("0x%0*" PRIX64, (e.bits + 3) / 4, value);
                    ImGui::SetItemTooltip("%" PRIu64 " unsigned\n%" PRId64 " signed\n%u bits at bit %zu", value, as_signed, e.bits, at);
                }
                ImGui::PopFont();
            }
            ImGui::EndTable();
        }
        if ((not data.empty()) and fold("Raw bytes"))
        {
            ImGui::PushFont(g_mono_font, 0.0f);
            for (std::size_t start = 0; start < data.size(); start += 8)
            {
                char line[64];
                int n = std::snprintf(line, sizeof(line), "%04zu: ", start);
                for (std::size_t i = start; i < std::min(start + 8, data.size()); ++i)
                {
                    n += std::snprintf(line + n, sizeof(line) - n, "%02X ", data[i]);
                }
                ImGui::TextUnformatted(line);
            }
            ImGui::PopFont();
        }
        endCard();
    }

    // A generic CoE slave can be given another layout. A drive's is on its Motor tab.
    void ProcessDataPanel::mappingCard(BusSession& session, Device& device)
    {
        beginCard("##mapping");
        if (fold("Change the mapping"))
        {
            char const* reason = nullptr;
            if (session.isOperatingAny())
            {
                reason = "The mapping is fixed while the bus cycles. Set the bus to PRE-OP to change it.";
                note(reason);
            }
            ImGui::BeginDisabled(reason != nullptr);
            if (session.configOf(device.index).manual_mapping)
            {
                info("The mapping below is written to the slave on the way to SAFE-OP.");
                if (button("Back to the slave's own mapping"))
                {
                    device.includeSlave();
                }
            }
            renderMappingEditor(device);
            ImGui::EndDisabled();
        }
        endCard();
    }

    void ProcessDataPanel::render(BusSession& session, Device& device)
    {
        PdoScan const scan = pdoLayout(session, device);
        PdoMapping mapping = scan.mapping;
        bool const missing = pdoLayoutMissing(session, device, scan);
        if (missing)
        {
            mapping = PdoMapping{};   // an old layout would misname the live bytes
        }

        std::vector<uint8_t> inputs;
        std::vector<uint8_t> outputs;
        auto snap = session.snapshot();
        if (device.isOperating() and snap and (device.index < static_cast<int>(snap->slaves.size())))
        {
            inputs  = snap->slaves[device.index].in_raw;
            outputs = snap->slaves[device.index].out_raw;
        }
        else if (missing)
        {
            return;
        }
        else
        {
            note("The values are live from SAFE-OP.");
        }
        float const gap   = px(14.0f);
        float const total = ImGui::GetContentRegionAvail().x;
        float width = total;
        bool const side_by_side = total >= px(700.0f);
        if (side_by_side)
        {
            width = (total - gap) / 2.0f;
        }
        group("##inputs", "Inputs, TxPDO", device, mapping.tx, inputs, width);
        if (side_by_side)
        {
            ImGui::SameLine(0.0f, gap);
        }
        group("##outputs", "Outputs, RxPDO", device, mapping.rx, outputs, width);
        if (device.has_coe and (not device.isMotor()))
        {
            mappingCard(session, device);
        }
    }
}
