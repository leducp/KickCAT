#include "SdoPanel.h"

#include <algorithm>
#include <cfloat>
#include <cctype>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "imgui.h"

#include "kickcat/Bus.h"
#include "kickcat/CoE/OD.h"

#include "BusSession.h"
#include "Theme.h"

namespace kickcat::kickui
{
    namespace
    {
        // Writer type picker = the library's basic data types (sizes/signedness from
        // CoE::basicDataTypes(), names from CoE::toString -- no per-type knowledge
        // duplicated here) plus a UI-only raw-hex fallback (DataType::UNKNOWN, last).
        std::vector<CoE::DataTypeInfo> const& writerTypes()
        {
            static std::vector<CoE::DataTypeInfo> const list = []
            {
                std::vector<CoE::DataTypeInfo> v(CoE::BASIC_DATA_TYPES.begin(), CoE::BASIC_DATA_TYPES.end());
                v.push_back({CoE::DataType::UNKNOWN, 0, false, false, false});  // RAW (hex)
                return v;
            }();
            return list;
        }

        char const* typeLabel(CoE::DataTypeInfo const& t)
        {
            if (t.type == CoE::DataType::UNKNOWN) { return "RAW (hex)"; }
            return CoE::toString(t.type);
        }

        // The writerTypes() index for a discovered CoE DataType; the raw-hex entry
        // (last) if the type is not one we offer.
        int typeIndexFor(CoE::DataType dt)
        {
            auto const& types = writerTypes();
            for (int i = 0; i < static_cast<int>(types.size()); ++i)
            {
                if (types[i].type == dt) { return i; }
            }
            return static_cast<int>(types.size()) - 1;
        }

        // The combo order must match Bus::Access (the index is sent verbatim).
        char const* const ACCESS_LABELS[] = {"PARTIAL", "COMPLETE", "EMULATE_COMPLETE"};
        static_assert(static_cast<int>(Bus::Access::PARTIAL) == 0, "access combo order");
        static_assert(static_cast<int>(Bus::Access::COMPLETE) == 1, "access combo order");
        static_assert(static_cast<int>(Bus::Access::EMULATE_COMPLETE) == 2, "access combo order");

        std::string hexDump(std::vector<uint8_t> const& data)
        {
            std::string out;
            char byte[4];
            for (auto b : data)
            {
                std::snprintf(byte, sizeof(byte), "%02X ", b);
                out += byte;
            }
            return out;
        }

        std::string formatValue(CoE::DataTypeInfo const& t, std::vector<uint8_t> const& data)
        {
            if (data.empty())
            {
                return "(empty)";
            }
            if (t.is_string)
            {
                return std::string(data.begin(), data.end());
            }
            if (t.size == 0)   // raw-hex (or any variable-length type)
            {
                return hexDump(data);
            }

            if (t.is_real)
            {
                char rbuf[64];
                if ((t.size == 4) and (data.size() >= 4))
                {
                    float f = 0.0f;
                    std::memcpy(&f, data.data(), 4);
                    std::snprintf(rbuf, sizeof(rbuf), "%g", static_cast<double>(f));
                    return rbuf;
                }
                if ((t.size == 8) and (data.size() >= 8))
                {
                    double d = 0.0;
                    std::memcpy(&d, data.data(), 8);
                    std::snprintf(rbuf, sizeof(rbuf), "%g", d);
                    return rbuf;
                }
                return hexDump(data);
            }

            uint64_t raw = 0;
            int width = t.size;
            if (width > static_cast<int>(data.size()))
            {
                width = static_cast<int>(data.size());
            }
            for (int i = 0; i < width; ++i)
            {
                raw |= static_cast<uint64_t>(data[i]) << (8 * i);
            }

            char buf[64];
            if (t.is_signed)
            {
                int64_t sval = static_cast<int64_t>(raw);
                int shift = 64 - 8 * width;
                // shift unsigned: a signed left-shift into the sign bit is UB. The
                // guard drops width 0 and 8, whose shift counts are out of range.
                if (shift > 0 and shift < 64)
                {
                    sval = static_cast<int64_t>(raw << shift) >> shift;
                }
                std::snprintf(buf, sizeof(buf), "%lld  (0x%llX)",
                              static_cast<long long>(sval), static_cast<unsigned long long>(raw));
            }
            else
            {
                std::snprintf(buf, sizeof(buf), "%llu  (0x%llX)",
                              static_cast<unsigned long long>(raw), static_cast<unsigned long long>(raw));
            }
            return buf;
        }

        std::vector<uint8_t> bytesFromHex(char const* text)
        {
            std::vector<uint8_t> out;
            char const* p = text;
            while (*p != '\0')
            {
                if ((*p == ' ') or (*p == ',') or (*p == ':') or (*p == '\t'))
                {
                    ++p;
                    continue;
                }
                if ((p[0] == '0') and ((p[1] == 'x') or (p[1] == 'X')))
                {
                    p += 2;
                    continue;
                }
                if (std::isxdigit(static_cast<unsigned char>(*p)) == 0)
                {
                    ++p;  // skip a stray non-hex char rather than spin or misparse
                    continue;
                }
                char pair[3] = {*p, '\0', '\0'};
                ++p;
                if (std::isxdigit(static_cast<unsigned char>(*p)) != 0)
                {
                    pair[1] = *p;
                    ++p;
                }
                out.push_back(static_cast<uint8_t>(std::strtol(pair, nullptr, 16)));
            }
            return out;
        }

        std::vector<uint8_t> bytesFromValue(CoE::DataTypeInfo const& t, char const* text, bool& ok)
        {
            ok = true;
            if (t.is_string)
            {
                return std::vector<uint8_t>(text, text + std::strlen(text));
            }
            if (t.size == 0)   // raw-hex
            {
                std::vector<uint8_t> const bytes = bytesFromHex(text);
                ok = not bytes.empty();
                return bytes;
            }
            if (t.is_real)
            {
                char* end = nullptr;
                double d = std::strtod(text, &end);
                ok = (end != text);   // at least one char consumed
                std::vector<uint8_t> out(t.size);
                if (t.size == 4)
                {
                    float f = static_cast<float>(d);
                    std::memcpy(out.data(), &f, 4);
                }
                else
                {
                    std::memcpy(out.data(), &d, 8);
                }
                return out;
            }
            char* end = nullptr;
            errno = 0;
            long long v = std::strtoll(text, &end, 0);
            ok = (end != text) and (errno != ERANGE);   // parsed something, not overflowed
            std::vector<uint8_t> out(t.size);
            for (int i = 0; i < t.size; ++i)
            {
                out[i] = static_cast<uint8_t>((static_cast<unsigned long long>(v) >> (8 * i)) & 0xFF);
            }
            return out;
        }

        uint16_t parseIndex(char const* text)
        {
            return static_cast<uint16_t>(std::strtol(text, nullptr, 0));
        }
    }

    bool SdoPanel::appliesTo(Device const& device) const
    {
        return device.has_coe;
    }

    void SdoPanel::render(BusSession& session, Device& device)
    {
        char const* no_mailbox = nullptr;
        if ((session.slaveAlStatus(device.index) & AL_STATE_MASK) < State::PRE_OP)
        {
            no_mailbox = "Needs the mailbox, which INIT does not have. Set this slave to PRE-OP.";
        }
        transferCard(device, no_mailbox);
        dictionaryCard(device, no_mailbox);
    }

    void SdoPanel::transferCard(Device& device, char const* no_mailbox)
    {
        auto const& types = writerTypes();
        int const raw = typeIndexFor(CoE::DataType::UNKNOWN);

        beginCard("##sdo");
        muted("SDO transfer");
        ImGui::SetNextItemWidth(px(80.0f));
        ImGui::InputText("##index", index_buf_, sizeof(index_buf_));
        ImGui::SetItemTooltip("Index");
        ImGui::SameLine();
        ImGui::TextUnformatted(":");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(px(44.0f));
        ImGui::InputInt("##subindex", &subindex_, 0, 0);
        ImGui::SetItemTooltip("Subindex");
        subindex_ = std::clamp(subindex_, 0, 255);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(px(140.0f));
        if (ImGui::BeginCombo("##type", typeLabel(types[type_])))
        {
            for (int i = 0; i <= raw; ++i)
            {
                if (ImGui::Selectable(typeLabel(types[i]), i == type_))
                {
                    type_ = i;
                }
            }
            ImGui::EndCombo();
        }
        ImGui::SetItemTooltip("Type of the value");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(px(170.0f));
        ImGui::Combo("##access", &access_, ACCESS_LABELS, IM_ARRAYSIZE(ACCESS_LABELS));
        ImGui::SetItemTooltip("Partial reads one subindex, complete the whole object at once");
        ImGui::SameLine();
        float const buttons = ImGui::CalcTextSize("ReadWrite").x + 4.0f * ImGui::GetStyle().FramePadding.x + 2.0f * ImGui::GetStyle().ItemSpacing.x;
        ImGui::SetNextItemWidth(std::max(px(100.0f), ImGui::GetContentRegionAvail().x - buttons));
        char const* example = "value to write";
        if (type_ == raw)
        {
            example = "e.g. 0F 00 7A 60";
        }
        ImGui::InputTextWithHint("##value", example, value_buf_, sizeof(value_buf_));

        // One transfer at a time: the result is single-slot, a second click would orphan the first.
        char const* reason = no_mailbox;
        if ((reason == nullptr) and last_ and (not last_->done))
        {
            reason = "A transfer is in progress";
        }
        ImGui::SameLine();
        if (button("Read", Look::plain, reason))
        {
            last_type_ = type_;  // freeze the interpretation used for this result
            write_msg_.clear();
            last_ = device.readSDO(parseIndex(index_buf_), static_cast<uint8_t>(subindex_), access_);
        }
        ImGui::SameLine();
        if (button("Write", Look::primary, reason))
        {
            bool ok = true;
            std::vector<uint8_t> const bytes = bytesFromValue(types[type_], value_buf_, ok);
            write_msg_ = "Not written: the value does not fit the type.";
            if (ok)
            {
                write_msg_.clear();
                last_ = device.writeSDO(parseIndex(index_buf_), static_cast<uint8_t>(subindex_), access_, bytes);
            }
        }

        if (no_mailbox != nullptr)
        {
            note(no_mailbox);
        }
        else
        {
            note("Writes are volatile until the slave stores them (0x1010).");
        }
        if (not write_msg_.empty())
        {
            beginBox(Tone::bad);
            ImGui::TextUnformatted(write_msg_.c_str());
            endBox();
        }
        else if (last_ and (not last_->done))
        {
            muted("Transfer in progress...");
        }
        else if (last_)
        {
            Tone tone = Tone::ok;
            if (not last_->ok)
            {
                tone = Tone::bad;
            }
            beginBox(tone);
            ImGui::TextUnformatted(last_->message.c_str());
            if (last_->ok and (not last_->data.empty()))
            {
                ImGui::PushFont(g_mono_font, 0.0f);
                if (last_type_ != raw)
                {
                    ImGui::Text("= %s", formatValue(types[last_type_], last_->data).c_str());
                    ImGui::SameLine();
                }
                muted(("[" + hexDump(last_->data) + "]").c_str());
                ImGui::PopFont();
            }
            endBox();
        }
        endCard();
    }

    void SdoPanel::dictionaryCard(Device& device, char const* no_mailbox)
    {
        beginCard("##dictionary");
        OdScan const scan = device.odScan();   // one coherent scan per frame
        muted("Object dictionary");
        ImGui::SameLine();
        if (scan.running)
        {
            ImGui::Text("scanning %d / %d", scan.count, scan.total);
        }
        else if (scan.scanned and (scan.total > 0) and (scan.count < scan.total))
        {
            // Aborted, e.g. by a bus state change: a partial count is not the whole dictionary.
            ImGui::TextColored(COLOR_YELLOW, "%d of %d objects, incomplete: discover again", scan.count, scan.total);
        }
        else if (scan.scanned)
        {
            ImGui::Text("%d objects", scan.count);
        }

        char const* discover = "Discover";
        if (scan.scanned)
        {
            discover = "Discover again";
        }
        char const* reason = no_mailbox;
        if (scan.running)
        {
            reason = "A discovery is running";
        }
        float const filter = px(220.0f);
        ImGui::SameLine();
        alignRight(filter + ImGui::GetStyle().ItemSpacing.x + ImGui::CalcTextSize(discover).x + 2.0f * ImGui::GetStyle().FramePadding.x);
        ImGui::SetNextItemWidth(filter);
        ImGui::InputTextWithHint("##odfilter", "Filter by name or index", filter_buf_, sizeof(filter_buf_));
        ImGui::SameLine();
        if (button(discover, Look::plain, reason, "Read every object the slave lists: it can take a while"))
        {
            device.discoverOD();
        }
        if (not scan.error.empty())
        {
            ImGui::TextColored(COLOR_RED, "%s", scan.error.c_str());
        }
        if (scan.running and (scan.total > 0))
        {
            ImGui::ProgressBar(static_cast<float>(scan.count) / static_cast<float>(scan.total), ImVec2(-FLT_MIN, px(6.0f)), "");
        }
        if (scan.scanned)
        {
            renderOdTable(scan.objects);
        }
        else
        {
            note("Not discovered yet. Click an object once listed to fill the transfer above.");
        }
        endCard();
    }

    void SdoPanel::renderOdTable(std::vector<OdObject> const& objects)
    {
        if (objects.empty())
        {
            return;
        }

        std::string filter = filter_buf_;
        for (auto& c : filter)
        {
            c = static_cast<char>(std::tolower(c));
        }

        if (not ImGui::BeginTable("##od", 6,
                ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_ScrollY,
                ImVec2(0.0f, px(420.0f))))
        {
            return;
        }
        ImGui::TableSetupColumn("Index",  ImGuiTableColumnFlags_WidthFixed, px(64.0f));
        ImGui::TableSetupColumn("Name",   ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Type",   ImGuiTableColumnFlags_WidthFixed, px(120.0f));
        ImGui::TableSetupColumn("Sub",    ImGuiTableColumnFlags_WidthFixed, px(36.0f));
        ImGui::TableSetupColumn("Access", ImGuiTableColumnFlags_WidthFixed, px(72.0f));
        ImGui::TableSetupColumn("Value",  ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableHeadersRow();

        // Access bits -> "ro"/"rw"/"wo" plus PDO mappability.
        auto accessStr = [](uint16_t a) -> std::string
        {
            bool r = (a & CoE::Access::READ)  != 0;
            bool w = (a & CoE::Access::WRITE) != 0;
            std::string s = "--";
            if (r and w) { s = "rw"; }
            else if (r)  { s = "ro"; }
            else if (w)  { s = "wo"; }
            if (a & CoE::Access::RxPDO) { s += " Rx"; }
            if (a & CoE::Access::TxPDO) { s += " Tx"; }
            return s;
        };
        // Compact code in the cell, full per-state breakdown on hover.
        auto accessCell = [&](uint16_t a)
        {
            ImGui::TextUnformatted(accessStr(a).c_str());
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("%s", CoE::Access::toString(a).c_str());
            }
        };

        // Value cell: formatted value, else the read error, else a write-only note.
        auto valueCell = [&](CoE::DataType data_type, std::vector<uint8_t> const& value,
                             std::string const& err, uint16_t access)
        {
            if (not value.empty())
            {
                ImGui::TextUnformatted(formatValue(writerTypes()[typeIndexFor(data_type)], value).c_str());
            }
            else if (not err.empty())
            {
                ImGui::TextColored(COLOR_RED, "%s", err.c_str());
            }
            else if ((access & CoE::Access::WRITE) and not (access & CoE::Access::READ))
            {
                ImGui::TextDisabled("(write-only)");
            }
        };

        for (auto const& obj : objects)
        {
            if (not filter.empty())
            {
                char idx_hex[8];
                std::snprintf(idx_hex, sizeof(idx_hex), "%04x", obj.index);
                std::string name_lower = obj.name;
                for (auto& c : name_lower)
                {
                    c = static_cast<char>(std::tolower(c));
                }
                if ((name_lower.find(filter) == std::string::npos)
                    and (std::string(idx_hex).find(filter) == std::string::npos))
                {
                    continue;
                }
            }

            bool complex = (obj.object_code == CoE::ObjectCode::ARRAY)
                        or (obj.object_code == CoE::ObjectCode::RECORD);

            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            char label[16];
            std::snprintf(label, sizeof(label), "0x%04X", obj.index);
            if (ImGui::Selectable(label, false, ImGuiSelectableFlags_SpanAllColumns))
            {
                std::snprintf(index_buf_, sizeof(index_buf_), "0x%04X", obj.index);
                subindex_ = 0;
                type_ = typeIndexFor(obj.data_type);  // prefill the discovered type
            }
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(obj.name.c_str());
            ImGui::TableNextColumn();
            if (complex) { ImGui::TextUnformatted(CoE::toString(obj.object_code)); }
            else         { ImGui::TextUnformatted(CoE::toString(obj.data_type)); }
            ImGui::TableNextColumn();
            ImGui::Text("%u", obj.max_subindex);
            ImGui::TableNextColumn();
            accessCell(obj.access);
            ImGui::TableNextColumn();
            valueCell(obj.data_type, obj.value, obj.value_error, obj.access);

            // RECORD/ARRAY sub-entries, indented under the object.
            for (auto const& se : obj.entries)
            {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                char slabel[24];
                std::snprintf(slabel, sizeof(slabel), "  .%u##%04x.%u", se.subindex, obj.index, se.subindex);
                if (ImGui::Selectable(slabel, false, ImGuiSelectableFlags_SpanAllColumns))
                {
                    std::snprintf(index_buf_, sizeof(index_buf_), "0x%04X", obj.index);
                    subindex_ = se.subindex;
                    type_ = typeIndexFor(se.data_type);
                }
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(se.name.c_str());
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(CoE::toString(se.data_type));
                ImGui::TableNextColumn();
                ImGui::Text("%u", se.subindex);
                ImGui::TableNextColumn();
                accessCell(se.access);
                ImGui::TableNextColumn();
                valueCell(se.data_type, se.value, se.value_error, se.access);
            }
        }
        ImGui::EndTable();
    }
}
