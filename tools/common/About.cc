#include "About.h"

#include <vector>

#include "imgui.h"

namespace kickcat::gui
{
    void renderAbout(char const* title)
    {
        struct License
        {
            char const* name;
            std::vector<unsigned char> text;
        };
        static License const LICENSES[] = {
#include "licenses.inc"
        };
        static License const* shown = LICENSES;

        bool open = true;
        float const em = ImGui::GetFontSize();
        ImGui::SetNextWindowSize(ImVec2(54.0f * em, 35.0f * em), ImGuiCond_Appearing);
        if (not ImGui::BeginPopupModal(title, &open))
        {
            return;
        }
        ImGui::BeginChild("##names", ImVec2(12.0f * em, 0.0f));
        for (License const& license : LICENSES)
        {
            if (ImGui::Selectable(license.name, &license == shown, ImGuiSelectableFlags_NoAutoClosePopups))
            {
                shown = &license;
            }
        }
        ImGui::EndChild();
        ImGui::SameLine();
        ImGui::BeginChild(shown->name, ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders);
        char const* text = reinterpret_cast<char const*>(shown->text.data());
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextUnformatted(text, text + shown->text.size());
        ImGui::PopTextWrapPos();
        ImGui::EndChild();
        ImGui::EndPopup();
    }
}
