#ifndef KICKCAT_TOOLS_KICKUI_THEME_H
#define KICKCAT_TOOLS_KICKUI_THEME_H

#include <array>
#include <cstdint>
#include <initializer_list>
#include <string>
#include <vector>

#include "imgui.h"

#include "kickcat/protocol.h"

// The Kick family look, copied from KickCam-ui (tools/ui/Theme): palette, tones, button looks,
// page/section/row layout and the rail. Keep the two copies in step until they are extracted.
namespace kickcat::kickui
{
    namespace color
    {
        constexpr ImU32 BACKGROUND = IM_COL32(13, 15, 18, 255);
        constexpr ImU32 VIEW       = IM_COL32(11, 12, 14, 255);
        constexpr ImU32 BAR        = IM_COL32(18, 20, 23, 255);
        constexpr ImU32 PANEL      = IM_COL32(22, 25, 29, 255);
        constexpr ImU32 PANEL2     = IM_COL32(28, 32, 36, 255);
        constexpr ImU32 PANEL3     = IM_COL32(37, 42, 48, 255);
        constexpr ImU32 LINE       = IM_COL32(47, 53, 60, 255);
        constexpr ImU32 INK        = IM_COL32(232, 234, 237, 255);
        constexpr ImU32 MUTED      = IM_COL32(163, 171, 182, 255);
        constexpr ImU32 DIM        = IM_COL32(111, 119, 129, 255);
        constexpr ImU32 ACCENT     = IM_COL32(90, 162, 255, 255);
        constexpr ImU32 ACCENT2    = IM_COL32(44, 107, 208, 255);
        constexpr ImU32 OK         = IM_COL32(76, 195, 138, 255);
        constexpr ImU32 WARN       = IM_COL32(242, 169, 59, 255);
        constexpr ImU32 BAD        = IM_COL32(255, 111, 97, 255);
        constexpr ImU32 INIT       = IM_COL32(176, 140, 245, 255);
    }

    ImVec4 vec(ImU32 color);

    // Fixed-width font for streaming numbers (set once from GuiApp::monoFont() in
    // main); null until then, callers fall back to the default font.
    extern ImFont* g_mono_font;

    // HiDPI UI scale (set from GuiApp::scale() in main). ImGui scales the font
    // and style but not hardcoded dimensions.
    extern float g_ui_scale;

    // Explicit pixel sizes (fixed table columns, item widths) go through this.
    float px(float v);

    // Colors and shapes of the design. Call once, after g_ui_scale is set.
    void applyTheme();

    enum class Tone
    {
        idle,
        ok,
        warn,
        bad,
        busy,
    };

    ImU32 toneColor(Tone tone);

    enum class Look
    {
        plain,
        primary,
        go,
        stop,
        ghost,
    };

    // Greyed with reason as its tooltip when reason is set, then never clicked.
    bool button(char const* label, Look look = Look::plain, char const* reason = nullptr, char const* tooltip = nullptr);
    bool smallButton(char const* label, Look look = Look::plain, char const* reason = nullptr, char const* tooltip = nullptr);

    // Pair each beginGreyed with endGreyed: the reason becomes the last item's tooltip.
    void beginGreyed(char const* reason);
    void endGreyed(char const* reason);

    void alignRight(float width);
    std::string elided(char const* text, float width);   // cut with "..." to fit
    void dot(Tone tone);
    void dot(ImU32 color);
    bool pill(char const* text, Tone tone, bool clickable = false);
    void muted(char const* text);
    void note(char const* text);
    void heading(char const* text);
    void big(char const* text, ImU32 color);

    // Page header, sections and rows. A row's control fills the rest of the line.
    void pageHeader(char const* title, char const* lead);
    void section(char const* title, char const* aside = nullptr);
    void row(char const* label, bool off = false);
    // A section closed until the user opens it. Its content needs no pop.
    bool fold(char const* label);

    // A colored box around what is drawn between begin and end, as wide as the window or as its content.
    void beginBox(Tone tone, bool full_width = true);
    void endBox();
    void info(char const* text);

    // A panel around what is drawn between begin and end, as high as its content. Width 0 fills the line.
    void beginCard(char const* id, float width = 0.0f);
    void endCard();

    struct Curve
    {
        ImU32 color;
        std::vector<float> const& values;
    };
    // The last capacity samples of each curve, the newest on the right, with the scale on the left.
    void chart(float height, std::size_t capacity, std::initializer_list<Curve> curves);
    // A colored square with its label, to name a curve.
    void legend(char const* label, ImU32 color);

    template<typename E>
    struct Choice
    {
        E value;
        char const* label;
        char const* tooltip{nullptr};
        char const* reason{nullptr}; // greys this choice alone
    };

    bool segment(char const* label, bool selected, char const* tooltip, char const* reason);

    // A row of mutually exclusive buttons. Reason greys them all. True when value changed.
    template<typename E, std::size_t N>
    bool segmented(char const* id, std::array<Choice<E>, N> const& choices, E& value, char const* reason = nullptr)
    {
        bool changed = false;
        ImGui::PushID(id);
        ImGui::BeginGroup();
        for (Choice<E> const& choice : choices)
        {
            if (&choice != choices.data())
            {
                ImGui::SameLine(0.0f, px(2.0f));
            }
            char const* why = choice.reason;
            if (reason != nullptr)
            {
                why = reason;
            }
            if (segment(choice.label, choice.value == value, choice.tooltip, why) and (choice.value != value))
            {
                value = choice.value;
                changed = true;
            }
        }
        ImGui::EndGroup();
        ImGui::PopID();
        return changed;
    }

    enum class Icon
    {
        bus,
        device,
        clock,
        log,
        simulator,
    };

    bool railButton(char const* label, Icon icon, bool selected, Tone badge, char const* reason = nullptr);

    extern ImVec4 const COLOR_RED;
    extern ImVec4 const COLOR_GREEN;
    extern ImVec4 const COLOR_YELLOW;
    extern ImVec4 const COLOR_DS402;

    // Per-ESM-state palette (shared by the topology borders, the slave list and the legend).
    extern ImVec4 const COLOR_ESM_INIT;
    extern ImVec4 const COLOR_ESM_PREOP;
    extern ImVec4 const COLOR_ESM_SAFEOP;
    extern ImVec4 const COLOR_ESM_OP;
    extern ImVec4 const COLOR_ESM_OTHER;

    // AL status byte layout (ETG.1000): low nibble = state, bit 4 = error.
    constexpr uint8_t AL_STATE_MASK = State::MASK_STATE;  // 0x0F
    constexpr uint8_t AL_ERROR_BIT  = State::ERROR_ACK;   // 0x10

    char const* stateLabel(uint8_t al_status);

    // ESM color from a raw AL status byte: the error bit wins, else by state.
    ImVec4 esmColor(uint8_t al_status);
    // Greyed to "unknown" when the bus has stopped responding.
    ImVec4 esmColor(uint8_t al_status, bool bus_lost);
    // Tone of the state pill: OP ok, SAFE-OP warn, PRE-OP busy, error bad, else idle.
    Tone esmTone(uint8_t al_status, bool bus_lost);

    struct StateButton
    {
        char const* label;
        State       state;
    };
    // EtherCAT state buttons for the common strip and the topology context menu.
    extern std::array<StateButton, 4> const STATE_BUTTONS;

    // One wording (and one color scheme) for the redundancy status, everywhere.
    constexpr char const* REDUNDANCY_ACTIVE_TEXT = "Cable redundancy: ACTIVE, a cable is broken (ring still closed)";
    constexpr char const* REDUNDANCY_OK_TEXT     = "Cable redundancy: ring intact";
    void renderRedundancyStatus(bool active);
}

#endif
