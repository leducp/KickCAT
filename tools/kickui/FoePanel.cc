#include "FoePanel.h"

#include <cstdio>
#include <string>
#include <vector>

#include <portable-file-dialogs.h>

#include "imgui.h"

#include "kickcat/OS/Filesystem.h"

#include "BusSession.h"
#include "Theme.h"

namespace kickcat::kickui
{
    namespace
    {
        std::string kib(uint32_t bytes)
        {
            char text[32];
            std::snprintf(text, sizeof(text), "%.1f KiB", static_cast<double>(bytes) / 1024.0);
            return text;
        }

        void textBox(Tone tone, std::string const& text)
        {
            beginBox(tone);
            ImGui::TextUnformatted(text.c_str());
            endBox();
        }
    }

    bool FoePanel::appliesTo(Device const& device) const
    {
        return device.has_foe;
    }

    void FoePanel::render(BusSession& session, Device& device)
    {
        beginCard("##foe");
        muted("File transfer (FoE)");
        char const* reason = nullptr;
        // BOOT is reached from INIT, with its own mailbox.
        if ((not bootstrap_) and ((session.slaveAlStatus(device.index) & AL_STATE_MASK) == State::INIT))
        {
            reason = "FoE needs the mailbox, which INIT does not have. Set this slave to PRE-OP, or go to BOOT.";
        }
        if (session.isOperatingAny())
        {
            reason = "FoE needs the cyclic loop stopped. Set the bus to PRE-OP.";
        }
        char const* unavailable = reason;
        bool const running = session.foeTransfer(device.index).running;
        if ((reason == nullptr) and running)
        {
            reason = "A transfer is running";
        }

        ImGui::BeginDisabled(running);
        row("Remote name");
        ImGui::SetNextItemWidth(px(280.0f));
        ImGui::InputTextWithHint("##name", "Default: the local file name", remote_name_, sizeof(remote_name_));
        row("Password");
        ImGui::SetNextItemWidth(px(120.0f));
        ImGui::InputScalar("##password", ImGuiDataType_U32, &password_, nullptr, nullptr, "%08X",
                           ImGuiInputTextFlags_CharsHexadecimal);
        row("Firmware update");
        ImGui::Checkbox("Go to BOOT first", &bootstrap_);
        ImGui::EndDisabled();

        if (button("Push file...", Look::primary, reason, "Send a file to the slave"))
        {
            auto selection = pfd::open_file("File to send to the slave", ".").result();
            if (not selection.empty())
            {
                std::string path = selection[0];
                std::string name = remote_name_;
                if (name.empty())
                {
                    name = filesystem::filename(path);
                }
                result<std::vector<uint8_t>> file = filesystem::readFile(path);
                if (file)
                {
                    message_.clear();
                    started_    = true;
                    pull_       = false;
                    cancelling_ = false;
                    session.writeFoE(device.index, name, password_, bootstrap_, std::move(*file));
                }
                else
                {
                    message_ = "Cannot read " + path + ": " + file.error().message();
                }
            }
        }
        ImGui::SameLine();
        char const* pull_reason = reason;
        if ((pull_reason == nullptr) and (remote_name_[0] == '\0'))
        {
            pull_reason = "Give the name of the file on the slave";
        }
        if (button("Pull file...", Look::plain, pull_reason, "Read a file from the slave"))
        {
            std::string path = pfd::save_file("Save the slave file as", remote_name_).result();
            if (not path.empty())
            {
                message_.clear();
                started_    = true;
                pull_       = true;
                saved_      = false;
                cancelling_ = false;
                save_path_  = path;
                session.readFoE(device.index, remote_name_, password_, bootstrap_);
            }
        }
        if (unavailable != nullptr)
        {
            note(unavailable);
        }
        renderTransfer(session, device.index);
        endCard();
    }

    void FoePanel::renderTransfer(BusSession& session, int slave_index)
    {
        if (not message_.empty())
        {
            textBox(Tone::bad, message_);
            return;
        }
        if (not started_)
        {
            return;
        }

        FoeTransfer transfer = session.foeTransfer(slave_index);
        if (transfer.running)
        {
            if (transfer.total != 0)
            {
                std::string label = kib(transfer.transferred) + " / " + kib(transfer.total);
                ImGui::ProgressBar(static_cast<float>(transfer.transferred) / static_cast<float>(transfer.total),
                                   ImVec2(-px(90.0f), 0.0f), label.c_str());
            }
            else
            {
                std::string label = kib(transfer.transferred);
                ImGui::ProgressBar(-1.0f * static_cast<float>(ImGui::GetTime()), ImVec2(-px(90.0f), 0.0f), label.c_str());
            }
            ImGui::SameLine();
            ImGui::BeginDisabled(cancelling_);
            if (ImGui::Button("Cancel"))
            {
                cancelling_ = true;
                session.cancelFoE(slave_index);
            }
            ImGui::EndDisabled();
            return;
        }

        if (not transfer.error.empty())
        {
            textBox(Tone::bad, transfer.error);
        }
        else
        {
            if (pull_ and not saved_)
            {
                saved_ = true;
                std::vector<uint8_t> file = session.takeFoeFile(slave_index);
                result<void> written = filesystem::writeFile(save_path_, file.data(), file.size());
                if (not written)
                {
                    message_ = "Cannot write " + save_path_ + ": " + written.error().message();
                    return;
                }
            }

            std::string done = "OK (" + std::to_string(transfer.transferred) + " bytes)";
            if (pull_)
            {
                done += ", saved to " + save_path_;
            }
            textBox(Tone::ok, done);
        }

        if (not transfer.warning.empty())
        {
            textBox(Tone::warn, transfer.warning);
        }
    }
}
