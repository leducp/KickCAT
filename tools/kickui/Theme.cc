#include "Theme.h"

#include <algorithm>
#include <cassert>
#include <cfloat>
#include <cmath>
#include <cstdio>

namespace kickcat::kickui
{
    ImFont* g_mono_font = nullptr;
    float   g_ui_scale  = 1.0f;

    namespace
    {
        constexpr float LABEL_WIDTH = 130.0f;

        struct Box
        {
            ImDrawListSplitter splitter;
            Tone  tone{Tone::idle};
            bool  full_width{true};
            float right{0.0f}; // screen x
            bool  open{false};
        };

        Box box_;

        struct Colors
        {
            ImU32 text;
            ImU32 border;
            ImU32 fill;
        };

        Colors toneColors(Tone tone)
        {
            switch (tone)
            {
                case Tone::ok:   { return {IM_COL32(159, 227, 192, 255), IM_COL32(40, 90, 64, 255),  IM_COL32(21, 41, 31, 255)}; }
                case Tone::warn: { return {IM_COL32(243, 211, 155, 255), IM_COL32(107, 75, 23, 255), IM_COL32(42, 36, 23, 255)}; }
                case Tone::bad:  { return {IM_COL32(255, 180, 172, 255), IM_COL32(109, 42, 36, 255), IM_COL32(46, 21, 18, 255)}; }
                case Tone::busy: { return {IM_COL32(188, 215, 251, 255), IM_COL32(36, 70, 110, 255), IM_COL32(22, 38, 58, 255)}; }
                case Tone::idle: { return {color::INK, color::LINE, IM_COL32(18, 20, 23, 225)}; }
            }
            return {color::INK, color::LINE, IM_COL32(18, 20, 23, 225)};
        }

        int pushLook(Look look)
        {
            int pushed = 0;
            auto push = [&pushed](ImGuiCol slot, ImU32 value)
            {
                ImGui::PushStyleColor(slot, value);
                ++pushed;
            };
            switch (look)
            {
                case Look::primary:
                {
                    push(ImGuiCol_Button, color::ACCENT2);
                    push(ImGuiCol_ButtonHovered, IM_COL32(53, 119, 220, 255));
                    push(ImGuiCol_ButtonActive, IM_COL32(63, 127, 224, 255));
                    push(ImGuiCol_Text, IM_COL32(255, 255, 255, 255));
                    break;
                }
                case Look::go:
                {
                    push(ImGuiCol_Button, IM_COL32(31, 107, 69, 255));
                    push(ImGuiCol_ButtonHovered, IM_COL32(37, 122, 80, 255));
                    push(ImGuiCol_ButtonActive, IM_COL32(44, 138, 90, 255));
                    push(ImGuiCol_Text, IM_COL32(255, 255, 255, 255));
                    break;
                }
                case Look::stop:
                {
                    push(ImGuiCol_Button, IM_COL32(122, 43, 38, 255));
                    push(ImGuiCol_ButtonHovered, IM_COL32(140, 50, 44, 255));
                    push(ImGuiCol_ButtonActive, IM_COL32(154, 58, 51, 255));
                    push(ImGuiCol_Text, IM_COL32(255, 255, 255, 255));
                    break;
                }
                case Look::ghost:
                {
                    push(ImGuiCol_Button, IM_COL32(0, 0, 0, 0));
                    break;
                }
                case Look::plain:
                {
                    break;
                }
            }
            return pushed;
        }

        // On a 24 x 24 grid.
        void drawIcon(ImDrawList* drawing, Icon icon, ImVec2 origin, float unit, ImU32 ink)
        {
            float const width = 1.8f * g_ui_scale;
            auto at = [&](float x, float y)
            {
                return ImVec2(origin.x + x * unit, origin.y + y * unit);
            };
            switch (icon)
            {
                case Icon::bus:
                {
                    drawing->AddRect(at(3, 9), at(8, 15), ink, unit, 0, width);
                    drawing->AddRect(at(16, 3), at(21, 9), ink, unit, 0, width);
                    drawing->AddRect(at(16, 15), at(21, 21), ink, unit, 0, width);
                    drawing->AddLine(at(8, 12), at(12, 12), ink, width);
                    drawing->AddLine(at(12, 6), at(12, 18), ink, width);
                    drawing->AddLine(at(12, 6), at(16, 6), ink, width);
                    drawing->AddLine(at(12, 18), at(16, 18), ink, width);
                    break;
                }
                case Icon::device:
                {
                    drawing->AddRect(at(6, 6), at(18, 18), ink, 1.5f * unit, 0, width);
                    for (float p : {9.0f, 15.0f})
                    {
                        drawing->AddLine(at(p, 3), at(p, 6), ink, width);
                        drawing->AddLine(at(p, 18), at(p, 21), ink, width);
                        drawing->AddLine(at(3, p), at(6, p), ink, width);
                        drawing->AddLine(at(18, p), at(21, p), ink, width);
                    }
                    break;
                }
                case Icon::clock:
                {
                    drawing->AddCircle(at(12, 12), 8.5f * unit, ink, 0, width);
                    drawing->AddLine(at(12, 7), at(12, 12), ink, width);
                    drawing->AddLine(at(12, 12), at(15.5f, 14), ink, width);
                    break;
                }
                case Icon::log:
                {
                    for (float y : {6.0f, 12.0f, 18.0f})
                    {
                        drawing->AddCircleFilled(at(4.5f, y), 1.3f * unit, ink);
                        drawing->AddLine(at(8, y), at(20, y), ink, width);
                    }
                    break;
                }
                case Icon::simulator:
                {
                    std::array<ImVec2, 6> const outline{at(4, 7), at(12, 3), at(20, 7), at(20, 17), at(12, 21), at(4, 17)};
                    drawing->AddPolyline(outline.data(), static_cast<int>(outline.size()), ink, ImDrawFlags_Closed, width);
                    drawing->AddLine(at(4, 7), at(12, 11), ink, width);
                    drawing->AddLine(at(20, 7), at(12, 11), ink, width);
                    drawing->AddLine(at(12, 11), at(12, 21), ink, width);
                    break;
                }
            }
        }
    }

    ImVec4 vec(ImU32 c)
    {
        return ImGui::ColorConvertU32ToFloat4(c);
    }

    float px(float v)
    {
        return v * g_ui_scale;
    }

    void applyTheme()
    {
        ImGuiStyle& style = ImGui::GetStyle();
        style.WindowRounding   = px(8.0f);
        style.ChildRounding    = 0.0f;
        style.PopupRounding    = px(6.0f);
        style.FrameRounding    = px(5.0f);
        style.GrabRounding     = px(4.0f);
        style.TabRounding      = px(6.0f);
        style.WindowPadding    = ImVec2(px(14.0f), px(12.0f));
        style.FramePadding     = ImVec2(px(8.0f), px(4.0f));
        style.ItemSpacing      = ImVec2(px(8.0f), px(6.0f));
        style.ScrollbarSize    = px(12.0f);
        style.DisabledAlpha    = 0.42f;
        style.WindowBorderSize = 1.0f;
        style.ChildBorderSize  = 1.0f;
        style.PopupBorderSize  = 1.0f;

        ImVec4* colors = style.Colors;
        colors[ImGuiCol_Text]                = vec(color::INK);
        colors[ImGuiCol_TextDisabled]        = vec(color::DIM);
        colors[ImGuiCol_WindowBg]            = vec(color::BACKGROUND);
        colors[ImGuiCol_ChildBg]             = vec(IM_COL32(0, 0, 0, 0));
        colors[ImGuiCol_PopupBg]             = vec(color::PANEL2);
        colors[ImGuiCol_Border]              = vec(color::LINE);
        colors[ImGuiCol_FrameBg]             = vec(color::PANEL2);
        colors[ImGuiCol_FrameBgHovered]      = vec(color::PANEL3);
        colors[ImGuiCol_FrameBgActive]       = vec(color::PANEL3);
        colors[ImGuiCol_MenuBarBg]           = vec(color::BAR);
        colors[ImGuiCol_ScrollbarBg]         = vec(IM_COL32(0, 0, 0, 0));
        colors[ImGuiCol_Button]              = vec(color::PANEL3);
        colors[ImGuiCol_ButtonHovered]       = vec(IM_COL32(47, 53, 61, 255));
        colors[ImGuiCol_ButtonActive]        = vec(IM_COL32(58, 65, 74, 255));
        colors[ImGuiCol_Header]              = vec(color::PANEL3);
        colors[ImGuiCol_HeaderHovered]       = vec(IM_COL32(31, 36, 42, 255));
        colors[ImGuiCol_HeaderActive]        = vec(IM_COL32(29, 51, 82, 255));
        colors[ImGuiCol_CheckMark]           = vec(color::ACCENT);
        colors[ImGuiCol_SliderGrab]          = vec(color::ACCENT);
        colors[ImGuiCol_SliderGrabActive]    = vec(IM_COL32(130, 185, 255, 255));
        colors[ImGuiCol_Separator]           = vec(color::LINE);
        colors[ImGuiCol_Tab]                 = vec(color::PANEL);
        colors[ImGuiCol_TabHovered]          = vec(color::PANEL3);
        colors[ImGuiCol_TabSelected]         = vec(color::VIEW);
        colors[ImGuiCol_TabSelectedOverline] = vec(color::ACCENT);
        colors[ImGuiCol_TableHeaderBg]       = vec(color::PANEL2);
        colors[ImGuiCol_TableBorderLight]    = vec(IM_COL32(34, 39, 44, 255));
        colors[ImGuiCol_TableBorderStrong]   = vec(color::LINE);
        colors[ImGuiCol_TableRowBgAlt]       = vec(IM_COL32(255, 255, 255, 6));
        colors[ImGuiCol_PlotLines]           = vec(color::ACCENT);
        colors[ImGuiCol_PlotHistogram]       = vec(color::ACCENT);
        colors[ImGuiCol_ModalWindowDimBg]    = vec(IM_COL32(4, 5, 7, 160));
        colors[ImGuiCol_TextSelectedBg]      = vec(IM_COL32(44, 107, 208, 120));
    }

    ImU32 toneColor(Tone tone)
    {
        switch (tone)
        {
            case Tone::ok:   { return color::OK; }
            case Tone::warn: { return color::WARN; }
            case Tone::bad:  { return color::BAD; }
            case Tone::busy: { return color::ACCENT; }
            case Tone::idle: { return color::DIM; }
        }
        return color::DIM;
    }

    bool button(char const* label, Look look, char const* reason, char const* tooltip)
    {
        int const pushed = pushLook(look);
        ImGui::BeginDisabled(reason != nullptr);
        bool const clicked = ImGui::Button(label);
        ImGui::EndDisabled();
        ImGui::PopStyleColor(pushed);
        if (reason != nullptr)
        {
            ImGui::SetItemTooltip("%s", reason);
        }
        else if (tooltip != nullptr)
        {
            ImGui::SetItemTooltip("%s", tooltip);
        }
        return clicked and (reason == nullptr);
    }

    bool smallButton(char const* label, Look look, char const* reason, char const* tooltip)
    {
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(px(7.0f), px(2.0f)));
        bool const clicked = button(label, look, reason, tooltip);
        ImGui::PopStyleVar();
        return clicked;
    }

    void beginGreyed(char const* reason)
    {
        ImGui::BeginDisabled(reason != nullptr);
    }

    void endGreyed(char const* reason)
    {
        ImGui::EndDisabled();
        if (reason != nullptr)
        {
            ImGui::SetItemTooltip("%s", reason);
        }
    }

    std::string elided(char const* text, float width)
    {
        std::string shown = text;
        if (ImGui::CalcTextSize(text).x <= width)
        {
            return shown;
        }
        while ((not shown.empty()) and (ImGui::CalcTextSize((shown + "...").c_str()).x > width))
        {
            shown.pop_back();
        }
        return shown + "...";
    }

    void dashed(ImDrawList* drawing, ImVec2 const* points, int count, ImU32 ink, float width)
    {
        float const dash  = px(6.0f);
        float const cycle = px(11.0f);
        float walked = 0.0f;
        for (int i = 1; i < count; ++i)
        {
            ImVec2 const a = points[i - 1];
            ImVec2 const b = points[i];
            float const length = std::hypot(b.x - a.x, b.y - a.y);
            for (float start = -std::fmod(walked, cycle); start < length; start += cycle)
            {
                float const from = std::max(start, 0.0f);
                float const to   = std::min(start + dash, length);
                if (from < to)
                {
                    drawing->AddLine(ImVec2(a.x + (b.x - a.x) * from / length, a.y + (b.y - a.y) * from / length),
                                     ImVec2(a.x + (b.x - a.x) * to / length, a.y + (b.y - a.y) * to / length), ink, width);
                }
            }
            walked += length;
        }
    }

    void alignRight(float width)
    {
        float const room = ImGui::GetContentRegionAvail().x - width;
        if (room > 0.0f)
        {
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + room);
        }
    }

    void dot(ImU32 c)
    {
        float const radius = px(4.5f);
        float const height = ImGui::GetTextLineHeight();
        ImVec2 const at = ImGui::GetCursorScreenPos();
        ImGui::GetWindowDrawList()->AddCircleFilled(ImVec2(at.x + radius, at.y + height / 2.0f), radius, c);
        ImGui::Dummy(ImVec2(2.0f * radius, height));
    }

    void dot(Tone tone)
    {
        dot(toneColor(tone));
    }

    bool pill(char const* text, Tone tone, bool clickable)
    {
        Colors const colors = toneColors(tone);
        ImVec2 const padding(px(9.0f), px(1.0f));
        ImVec2 const label = ImGui::CalcTextSize(text);
        ImVec2 const size(label.x + 2.0f * padding.x, label.y + 2.0f * padding.y);
        ImVec2 const at = ImGui::GetCursorScreenPos();
        bool clicked = false;
        if (clickable)
        {
            clicked = ImGui::InvisibleButton(text, size, ImGuiButtonFlags_EnableNav);
        }
        else
        {
            ImGui::Dummy(size);
        }
        ImDrawList* drawing = ImGui::GetWindowDrawList();
        ImVec2 const end(at.x + size.x, at.y + size.y);
        drawing->AddRectFilled(at, end, colors.fill, size.y / 2.0f);
        drawing->AddRect(at, end, colors.border, size.y / 2.0f);
        drawing->AddText(ImVec2(at.x + padding.x, at.y + padding.y), colors.text, text);
        return clicked;
    }

    void muted(char const* text)
    {
        ImGui::PushStyleColor(ImGuiCol_Text, color::MUTED);
        ImGui::TextUnformatted(text);
        ImGui::PopStyleColor();
    }

    void note(char const* text)
    {
        ImGui::PushTextWrapPos(0.0f);
        muted(text);
        ImGui::PopTextWrapPos();
    }

    void heading(char const* text)
    {
        ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 1.2f);
        ImGui::TextUnformatted(text);
        ImGui::PopFont();
    }

    void big(char const* text, ImU32 c)
    {
        ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 2.0f);
        ImGui::PushStyleColor(ImGuiCol_Text, c);
        ImGui::TextUnformatted(text);
        ImGui::PopStyleColor();
        ImGui::PopFont();
    }

    void pageHeader(char const* title, char const* lead)
    {
        heading(title);
        if (lead != nullptr)
        {
            note(lead);
        }
        ImGui::Separator();
    }

    void section(char const* title, char const* aside)
    {
        ImGui::Spacing();
        ImGui::TextUnformatted(title);
        if (aside != nullptr)
        {
            ImGui::SameLine();
            muted(aside);
        }
        ImGui::Spacing();
    }

    void row(char const* label, bool off)
    {
        ImU32 shade = color::MUTED;
        if (off)
        {
            shade = color::DIM;
        }
        ImGui::AlignTextToFramePadding();
        ImGui::PushStyleColor(ImGuiCol_Text, shade);
        ImGui::TextUnformatted(label);
        ImGui::PopStyleColor();
        ImGui::SameLine(px(LABEL_WIDTH));
        ImGui::SetNextItemWidth(-FLT_MIN);
    }

    bool fold(char const* label)
    {
        ImGui::PushStyleColor(ImGuiCol_Text, color::MUTED);
        bool const open = ImGui::TreeNodeEx(label, ImGuiTreeNodeFlags_NoTreePushOnOpen | ImGuiTreeNodeFlags_SpanAvailWidth);
        ImGui::PopStyleColor();
        return open;
    }

    void beginCard(char const* id, float width)
    {
        ImGui::PushStyleColor(ImGuiCol_ChildBg, color::PANEL);
        ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, px(6.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(px(12.0f), px(10.0f)));
        ImGui::BeginChild(id, ImVec2(width, 0.0f), ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY);
        ImGui::PopStyleVar(2);
        ImGui::PopStyleColor();
    }

    void endCard()
    {
        ImGui::EndChild();
    }

    void chart(float height, std::size_t capacity, std::initializer_list<Curve> curves)
    {
        float lo = 0.0f;
        float hi = 0.0f;
        bool any = false;
        for (Curve const& curve : curves)
        {
            for (float value : curve.values)
            {
                if (not any)
                {
                    lo  = value;
                    hi  = value;
                    any = true;
                }
                lo = std::min(lo, value);
                hi = std::max(hi, value);
            }
        }
        float const middle = (lo + hi) / 2.0f;
        float half = (hi - lo) / 2.0f * 1.1f;
        if (half < 0.01f)
        {
            half = 0.5f;
        }

        float const scale = px(64.0f);
        ImVec2 const at = ImGui::GetCursorScreenPos();
        ImVec2 const size(ImGui::GetContentRegionAvail().x, height);
        ImGui::Dummy(size);
        ImDrawList* drawing = ImGui::GetWindowDrawList();
        float const left   = at.x + scale;
        float const right  = at.x + size.x;
        float const inset  = ImGui::GetTextLineHeight() / 2.0f;
        float const top    = at.y + inset;
        float const bottom = at.y + size.y - inset;
        auto y_of = [&](float value)
        {
            return bottom - (value - (middle - half)) / (2.0f * half) * (bottom - top);
        };

        ImGui::PushFont(g_mono_font, 0.0f);
        for (float value : {middle + half, middle, middle - half})
        {
            char text[24];
            float shown = value;
            if (std::abs(shown) < 0.005f)
            {
                shown = 0.0f;   // never "-0.00"
            }
            std::snprintf(text, sizeof(text), "%.2f", static_cast<double>(shown));
            float const y = y_of(value);
            drawing->AddText(ImVec2(at.x, y - inset), color::MUTED, text);
            drawing->AddLine(ImVec2(left, y), ImVec2(right, y), IM_COL32(34, 39, 44, 255));
        }
        ImGui::PopFont();

        float const step = (right - left) / static_cast<float>(capacity - 1);
        for (Curve const& curve : curves)
        {
            std::size_t const count = curve.values.size();
            for (std::size_t i = 1; i < count; ++i)
            {
                float const x = right - step * static_cast<float>(count - 1 - i);
                drawing->AddLine(ImVec2(x - step, y_of(curve.values[i - 1])), ImVec2(x, y_of(curve.values[i])), curve.color, px(1.6f));
            }
        }
    }

    void legend(char const* label, ImU32 c)
    {
        float const side = px(9.0f);
        float const height = ImGui::GetTextLineHeight();
        ImVec2 const at = ImGui::GetCursorScreenPos();
        ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(at.x, at.y + (height - side) / 2.0f), ImVec2(at.x + side, at.y + (height + side) / 2.0f), c, px(2.0f));
        ImGui::Dummy(ImVec2(side, height));
        ImGui::SameLine(0.0f, px(5.0f));
        muted(label);
    }

    void beginBox(Tone tone, bool full_width)
    {
        assert(not box_.open);
        box_.open       = true;
        box_.tone       = tone;
        box_.full_width = full_width;
        box_.splitter.Split(ImGui::GetWindowDrawList(), 2);
        box_.splitter.SetCurrentChannel(ImGui::GetWindowDrawList(), 1);
        float const padding = px(8.0f);
        box_.right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
        ImGui::BeginGroup();
        ImGui::Dummy(ImVec2(0.0f, padding - ImGui::GetStyle().ItemSpacing.y));
        ImGui::Indent(padding);
        ImGui::PushTextWrapPos(ImGui::GetCursorPos().x + ImGui::GetContentRegionAvail().x - 2.0f * padding);
        ImGui::PushStyleColor(ImGuiCol_Text, toneColors(tone).text);
    }

    void endBox()
    {
        assert(box_.open);
        float const padding = px(8.0f);
        ImGui::PopStyleColor();
        ImGui::PopTextWrapPos();
        ImGui::Unindent(padding);
        ImGui::Dummy(ImVec2(0.0f, padding - ImGui::GetStyle().ItemSpacing.y));
        ImGui::EndGroup();
        ImDrawList* drawing = ImGui::GetWindowDrawList();
        ImVec2 const min = ImGui::GetItemRectMin();
        ImVec2 max(box_.right, ImGui::GetItemRectMax().y);
        if (not box_.full_width)
        {
            max.x = ImGui::GetItemRectMax().x + padding;
        }
        Colors const colors = toneColors(box_.tone);
        box_.splitter.SetCurrentChannel(drawing, 0);
        drawing->AddRectFilled(min, max, colors.fill, px(6.0f));
        drawing->AddRect(min, max, colors.border, px(6.0f));
        box_.splitter.Merge(drawing);
        box_.open = false;
    }

    void info(char const* text)
    {
        beginBox(Tone::busy);
        ImGui::TextUnformatted(text);
        endBox();
    }

    bool segment(char const* label, bool selected, char const* tooltip, char const* reason)
    {
        if (selected)
        {
            ImGui::PushStyleColor(ImGuiCol_Button, color::ACCENT2);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, color::ACCENT2);
            ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(255, 255, 255, 255));
        }
        else
        {
            ImGui::PushStyleColor(ImGuiCol_Button, color::PANEL);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, color::PANEL3);
            ImGui::PushStyleColor(ImGuiCol_Text, color::MUTED);
        }
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(px(9.0f), px(3.0f)));
        ImGui::BeginDisabled(reason != nullptr);
        bool const clicked = ImGui::Button(label);
        ImGui::EndDisabled();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor(3);
        if (reason != nullptr)
        {
            ImGui::SetItemTooltip("%s", reason);
        }
        else if (tooltip != nullptr)
        {
            ImGui::SetItemTooltip("%s", tooltip);
        }
        return clicked and (reason == nullptr);
    }

    bool railButton(char const* label, Icon icon, bool selected, Tone badge, char const* reason)
    {
        ImVec2 const size(ImGui::GetContentRegionAvail().x, px(54.0f));
        ImVec2 const at = ImGui::GetCursorScreenPos();
        ImGui::BeginDisabled(reason != nullptr);
        bool const clicked = ImGui::InvisibleButton(label, size, ImGuiButtonFlags_EnableNav);
        ImGui::EndDisabled();
        bool const hovered = ImGui::IsItemHovered() and (reason == nullptr);
        if (reason != nullptr)
        {
            ImGui::SetItemTooltip("%s", reason);
        }
        ImDrawList* drawing = ImGui::GetWindowDrawList();
        ImVec2 const end(at.x + size.x, at.y + size.y);
        if (selected or hovered)
        {
            drawing->AddRectFilled(at, end, color::PANEL3, px(6.0f));
        }
        if (selected)
        {
            drawing->AddRectFilled(ImVec2(at.x - px(4.0f), at.y + px(8.0f)), ImVec2(at.x - px(1.0f), end.y - px(8.0f)),
                                   color::ACCENT, px(2.0f));
        }
        ImU32 ink = color::MUTED;
        if (selected or hovered)
        {
            ink = color::INK;
        }
        if (reason != nullptr)
        {
            ink = color::DIM;
        }
        float const unit = px(22.0f) / 24.0f;
        drawIcon(drawing, icon, ImVec2(at.x + (size.x - 24.0f * unit) / 2.0f, at.y + px(6.0f)), unit, ink);
        float const font = ImGui::GetStyle().FontSizeBase * 0.9f;
        ImGui::PushFont(nullptr, font);
        ImVec2 const text = ImGui::CalcTextSize(label);
        drawing->AddText(ImVec2(at.x + (size.x - text.x) / 2.0f, end.y - text.y - px(6.0f)), ink, label);
        ImGui::PopFont();
        if (badge != Tone::idle)
        {
            drawing->AddCircleFilled(ImVec2(end.x - px(12.0f), at.y + px(9.0f)), px(4.0f), toneColor(badge));
        }
        return clicked and (reason == nullptr);
    }

    ImVec4 const COLOR_RED    = vec(color::BAD);
    ImVec4 const COLOR_GREEN  = vec(color::OK);
    ImVec4 const COLOR_YELLOW = vec(color::WARN);
    ImVec4 const COLOR_DS402  = vec(color::ACCENT);

    ImVec4 const COLOR_ESM_INIT   = vec(color::INIT);
    ImVec4 const COLOR_ESM_PREOP  = vec(color::ACCENT);
    ImVec4 const COLOR_ESM_SAFEOP = vec(color::WARN);
    ImVec4 const COLOR_ESM_OP     = vec(color::OK);
    ImVec4 const COLOR_ESM_OTHER  = vec(color::DIM);

    char const* stateLabel(uint8_t al_status)
    {
        return toShortString(static_cast<State>(al_status & AL_STATE_MASK));
    }

    ImVec4 esmColor(uint8_t al_status)
    {
        if (al_status & AL_ERROR_BIT)
        {
            return COLOR_RED;
        }
        State st = static_cast<State>(al_status & AL_STATE_MASK);
        if (st == State::OPERATIONAL) { return COLOR_ESM_OP; }
        if (st == State::SAFE_OP)     { return COLOR_ESM_SAFEOP; }
        if (st == State::PRE_OP)      { return COLOR_ESM_PREOP; }
        if (st == State::INIT)        { return COLOR_ESM_INIT; }
        return COLOR_ESM_OTHER;
    }

    ImVec4 esmColor(uint8_t al_status, bool bus_lost)
    {
        if (bus_lost)
        {
            return COLOR_ESM_OTHER;
        }
        return esmColor(al_status);
    }

    Tone esmTone(uint8_t al_status, bool bus_lost)
    {
        if (bus_lost)
        {
            return Tone::idle;
        }
        if (al_status & AL_ERROR_BIT)
        {
            return Tone::bad;
        }
        State st = static_cast<State>(al_status & AL_STATE_MASK);
        if (st == State::OPERATIONAL) { return Tone::ok; }
        if (st == State::SAFE_OP)     { return Tone::warn; }
        if (st == State::PRE_OP)      { return Tone::busy; }
        return Tone::idle;
    }

    std::array<StateButton, 4> const STATE_BUTTONS = {{
        {"INIT",    State::INIT},
        {"PRE-OP",  State::PRE_OP},
        {"SAFE-OP", State::SAFE_OP},
        {"OP",      State::OPERATIONAL},
    }};
}
