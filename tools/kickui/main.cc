#include <algorithm>
#include <array>
#include <cfloat>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#ifdef __linux__
#include <unistd.h>
#endif

#include <portable-file-dialogs.h>

#include "imgui.h"

#include "About.h"
#include "GuiApp.h"

#include "BusProtocol.h"
#include "BusSession.h"
#include "EventLog.h"
#include "FoePanel.h"
#include "MotorPanel.h"
#include "Panel.h"
#include "ProcessDataPanel.h"
#include "PrivilegeHelper.h"
#include "SdoPanel.h"
#include "SimGraph.h"
#include "Simulator.h"
#include "Theme.h"
#include "TopologyView.h"

namespace kickcat::kickui
{
    namespace
    {
        // Config for including a motor straight from the slave-list checkbox: a
        // real encoder resolution (matching the MotorPanel default) so SI
        // setpoints map to meaningful raw ticks. A bare OperateConfig{} would use
        // 1 tick/rev and scale every setpoint to ~0 (motor never moves). The user
        // refines units in the Control tab, which re-configures.
        OperateConfig defaultMotorConfig()
        {
            OperateConfig c;
            c.units.encoder_ticks_per_rev = 524288.0;
            c.units.gear_ratio            = 1.0;
            c.units.rated_torque_Nm       = 1.0;
            return c;
        }

        // pfd needs an existing directory to open in; a relative path or a bare
        // filename in a text field otherwise lands the dialog in an arbitrary
        // place. Resolve the field to the absolute folder that contains it.
        std::string dialogStartDir(char const* path)
        {
            namespace fs = std::filesystem;
            std::error_code ec;
            if ((path == nullptr) or (path[0] == '\0'))
            {
                return fs::current_path(ec).string();
            }
            fs::path p = fs::absolute(path, ec);
            if (ec)
            {
                return fs::current_path(ec).string();
            }
            if (not fs::is_directory(p, ec))
            {
                p = p.parent_path();
            }
            if (p.empty() or not fs::exists(p, ec))
            {
                return fs::current_path(ec).string();
            }
            return p.string();
        }

        // A dialog returns an absolute path; store it relative to the working
        // directory so it matches the defaults and stays portable in saved scenes.
        // A path outside the working dir just grows "../" -- the user's problem if
        // they move things. Fall back to the absolute path only if relative fails.
        std::string relativeToCwd(std::string const& absolute)
        {
            namespace fs = std::filesystem;
            std::error_code ec;
            fs::path rel = fs::relative(absolute, fs::current_path(ec), ec);
            if (ec or rel.empty())
            {
                return absolute;
            }
            return rel.generic_string();
        }
    }

    // Tabbed shell: interface + slave list on the left, panels (as tabs) for the
    // selected slave on the right.
    class Shell
    {
    public:
        // Preload a scene for "Launch Simulator"; path from $KICKCAT_SIM_SCENE, else
        // the default below. A missing file falls back to the built-in 1-slave default.
        Shell()
        {
            if (char const* env = std::getenv("KICKCAT_SIM_SCENE"); env != nullptr and env[0] != '\0')
            {
                std::snprintf(sim_scene_path_, sizeof(sim_scene_path_), "%s", env);
            }
            std::string msg;
            scene_.load(sim_scene_path_, msg);
        }

        ~Shell()
        {
            // Stop the bus thread (release the Bus/Link) BEFORE the sim/tap it talks
            // to goes away, so the RT loop never cycles against a half-torn-down tap
            // during shutdown.
            session_.disconnect();
#ifdef __linux__
            stopSimulator();  // don't leave a child network_simulator running
#endif
        }

        void render()
        {
            session_.update();
            if (not session_.isConnected())
            {
                bus_lost_ = false;  // reset across reconnects
                sim_gone_ = false;
                resetBusState();
                dropJitter();
            }
            else
            {
                includeMappableOnce();
                driveBusState();
                // The loop can stop without the switch (bus loss, a slave sent to INIT): show where the bus fell.
                bool const operating = session_.isOperatingAny();
                if (was_operating_ and not operating and not bus_pending_)
                {
                    bus_state_ = State::PRE_OP;
                }
                was_operating_ = operating;
                followSlaveStates();
                detectBusLoss();
            }

            // Map discovered (scan-order) slaves back to editor S# so all views
            // label a given slave identically -- only when this is our sim (tap)
            // and the counts line up; otherwise fall back to the scan index.
            scan_to_editor_    = scene_.scanToEditorOrder();
            use_editor_labels_ = false;
            auto snap = session_.snapshot();
            if (session_.isConnected() and (session_.interfaceName().rfind("tap:", 0) == 0))
            {
                if (snap and (snap->slaves.size() == scan_to_editor_.size()))
                {
                    use_editor_labels_ = true;
                }
            }
            event_log_.update(snap, session_.isConnected(), bus_lost_,
                              [this](int i) { return slaveLabel(i); });
            for (Notice& n : session_.takeNotices())
            {
                event_log_.add(n.severity, std::move(n.text));
            }
            selectDetectedInterface();

#ifdef __linux__
            // Drained every frame whatever the page, so the simulator's return ring never backs up.
            reapSimulator();
            pollSimulator();
#endif

            renderMenuBar();
            toolbar();
            body();
            statusBar();
            renderPrivilegeDialog();
        }

    private:
        enum class Page
        {
            bus,
            device,
            clocks,
            log,
            simulator,
        };

        // Detection just finished: pre-select the first interface where an EtherCAT network
        // answered (unless one is already chosen). Runs every frame, whatever the page.
        void selectDetectedInterface()
        {
            if (session_.isDetecting() or not detect_was_running_)
            {
                return;
            }
            detect_was_running_ = false;
            auto const& ifaces = session_.interfaces();
            bool keep = (iface_index_ >= 0) and (iface_index_ < static_cast<int>(ifaces.size()))
                    and (session_.detectResult(ifaces[iface_index_].name) > 0);
            if (keep)
            {
                return;
            }
            for (int i = 0; i < static_cast<int>(ifaces.size()); ++i)
            {
                if (session_.detectResult(ifaces[i].name) > 0)
                {
                    iface_index_ = i;
                    return;
                }
            }
        }

        int slaveCount()
        {
            return static_cast<int>(session_.devices().size());
        }

        std::string slaveCountText()
        {
            return counted(static_cast<std::size_t>(slaveCount()), "slave");
        }

        // The pages that show bus content fall back to the connect page while there is no bus.
        bool showingConnect() const
        {
            bool const needs_bus = (page_ != Page::log) and (page_ != Page::simulator);
            return needs_bus and not session_.isConnected();
        }

        void verticalSeparator()
        {
            ImVec2 const at = ImGui::GetCursorScreenPos();
            float const height = ImGui::GetFrameHeight();
            ImGui::GetWindowDrawList()->AddLine(ImVec2(at.x + px(4.0f), at.y), ImVec2(at.x + px(4.0f), at.y + height), color::LINE);
            ImGui::Dummy(ImVec2(px(8.0f), height));
        }

        void toolbar()
        {
            ImGui::PushStyleColor(ImGuiCol_ChildBg, color::PANEL2);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(px(10.0f), px(8.0f)));
            float const height = ImGui::GetFrameHeight() + px(16.0f);
            ImGui::BeginChild("##toolbar", ImVec2(0.0f, height), ImGuiChildFlags_AlwaysUseWindowPadding,
                              ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
            ImGui::PopStyleVar();
            ImGui::PopStyleColor();
            busChip();
            if (session_.isConnected())
            {
                ImGui::SameLine();
                if (button("Disconnect"))
                {
                    resetBusState();
                    session_.disconnect();
                }
            }
            ImGui::SameLine();
            verticalSeparator();
            ImGui::SameLine();
            busStateSwitch();
            ImGui::SameLine();
            verticalSeparator();
            ImGui::SameLine();
            ImGui::AlignTextToFramePadding();
            muted("Cycle");
            ImGui::SetItemTooltip("%s", SET_AT_CONNECT);
            ImGui::SameLine();
            ImGui::Text("%d ms", cycle_ms_);
            ImGui::SetItemTooltip("%s", SET_AT_CONNECT);
            ImGui::SameLine();
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + (ImGui::GetFrameHeight() - ImGui::GetTextLineHeight()) / 2.0f - px(1.0f));
            if (dc_enable_)
            {
                pill("DC on", Tone::busy);
            }
            else
            {
                pill("DC off", Tone::idle);
            }
            ImGui::SetItemTooltip("%s", SET_AT_CONNECT);
            ImGui::SameLine();
            alignRight(ImGui::CalcTextSize("Stop all drives").x + 2.0f * ImGui::GetStyle().FramePadding.x);
            stopAllDrives();
            ImGui::EndChild();
        }

        // Slaves whose AL status matches, as the snapshot has it.
        int slavesWith(uint8_t mask, uint8_t value)
        {
            int count = 0;
            for (int i = 0; i < slaveCount(); ++i)
            {
                if ((session_.slaveAlStatus(i) & mask) == value)
                {
                    count += 1;
                }
            }
            return count;
        }

        Tone busTone()
        {
            if (bus_lost_ or (slavesWith(AL_ERROR_BIT, AL_ERROR_BIT) > 0))
            {
                return Tone::warn;
            }
            return Tone::ok;
        }

        // The slaves can move without the switch: show a state one of them is in.
        void followSlaveStates()
        {
            if (bus_pending_ or bus_lost_ or (slavesWith(AL_STATE_MASK, static_cast<uint8_t>(bus_state_)) > 0))
            {
                return;
            }
            for (auto const& btn : STATE_BUTTONS)
            {
                if (slavesWith(AL_STATE_MASK, static_cast<uint8_t>(btn.state)) > 0)
                {
                    bus_state_ = btn.state;
                }
            }
        }

        void detectBusLoss()
        {
            auto const snap = session_.snapshot();
            bus_lost_ = sim_gone_ or (snap and snap->bus_silent);
        }

        std::string busStateText()
        {
            if (bus_lost_)
            {
                return "Bus not responding";
            }
            if (bus_state_ == State::OPERATIONAL)
            {
                return "Operating";
            }
            return toShortString(bus_state_);
        }

        struct DcState
        {
            char const* text;
            Tone tone;
        };

        DcState dcState()
        {
            if (not dc_enable_)
            {
                return {"DC off", Tone::idle};
            }
            auto const snap = session_.snapshot();
            if (bus_lost_ or (not snap) or (not snap->dc.active))
            {
                return {"DC idle", Tone::idle};
            }
            if (snap->dc.locked)
            {
                return {"DC locked", Tone::ok};
            }
            return {"DC acquiring", Tone::warn};
        }

        void busChip()
        {
            Tone tone = Tone::idle;
            std::string name = "No bus";
            std::string where;
            std::string state = "Not connected";
            char const* tip = "Choose an interface and connect";
            if (session_.isConnecting())
            {
                tone  = Tone::busy;
                name  = session_.interfaceName();
                state = "Connecting";
            }
            else if (session_.isConnected())
            {
                tone  = busTone();
                name  = session_.interfaceName();
                where = slaveCountText();
                state = busStateText();
                tip   = "Open the bus topology";
            }

            float const padding  = px(10.0f);
            float const gap      = px(8.0f);
            float const dot_size = px(9.0f);
            float width = padding + dot_size + gap + ImGui::CalcTextSize(name.c_str()).x + gap + ImGui::CalcTextSize(state.c_str()).x + padding;
            if (not where.empty())
            {
                width += gap + ImGui::CalcTextSize(where.c_str()).x;
            }
            ImVec2 const size(width, ImGui::GetFrameHeight());
            ImVec2 const at = ImGui::GetCursorScreenPos();
            if (ImGui::InvisibleButton("##bus_chip", size, ImGuiButtonFlags_EnableNav))
            {
                page_ = Page::bus;
            }
            ImGui::SetItemTooltip("%s", tip);
            ImU32 border = color::LINE;
            if (ImGui::IsItemHovered())
            {
                border = IM_COL32(71, 80, 90, 255);
            }
            ImDrawList* drawing = ImGui::GetWindowDrawList();
            ImVec2 const end(at.x + size.x, at.y + size.y);
            drawing->AddRectFilled(at, end, color::PANEL3, px(6.0f));
            drawing->AddRect(at, end, border, px(6.0f));
            float const middle = at.y + size.y / 2.0f;
            float x = at.x + padding;
            drawing->AddCircleFilled(ImVec2(x + dot_size / 2.0f, middle), dot_size / 2.0f, toneColor(tone));
            x += dot_size + gap;
            float const text_y = middle - ImGui::GetTextLineHeight() / 2.0f;
            drawing->AddText(ImVec2(x, text_y), color::INK, name.c_str());
            x += ImGui::CalcTextSize(name.c_str()).x + gap;
            if (not where.empty())
            {
                drawing->AddText(ImVec2(x, text_y), color::MUTED, where.c_str());
                x += ImGui::CalcTextSize(where.c_str()).x + gap;
            }
            drawing->AddText(ImVec2(x, text_y), color::MUTED, state.c_str());
        }

        // ETG.1000-6 state meanings, as the switch and the ladder explain them.
        static char const* stateTip(State state)
        {
            switch (state)
            {
                case State::INIT:        { return "INIT: no mailbox, no process data. Stops the cyclic loop."; }
                case State::PRE_OP:      { return "PRE-OP: mailbox only (SDO, FoE). Stops the cyclic loop; the mapping can change."; }
                case State::SAFE_OP:     { return "SAFE-OP: writes the PDO mapping of the mapped slaves and starts the cyclic loop.\nInputs are valid, outputs held safe."; }
                case State::OPERATIONAL: { return "OP: outputs are applied. Goes through SAFE-OP first if needed."; }
                default:                 { return ""; }
            }
        }

        // Why no state can be requested now, null when one can.
        char const* stateLocked() const
        {
            if (not session_.isConnected())
            {
                return "Connect to a bus first";
            }
            if (bus_lost_)
            {
                return "No slave answers: check the cable and the power, then rescan";
            }
            if (bus_pending_)
            {
                return "The bus is changing state: wait until it finishes";
            }
            return nullptr;
        }

        // One switch for the whole bus, following the EtherCAT state machine: the PDO mapping is
        // written on the way from PRE-OP to SAFE-OP, and leaving SAFE-OP downwards stops the loop.
        void busStateSwitch()
        {
            ImGui::AlignTextToFramePadding();
            muted("Bus state");
            ImGui::SameLine();
            ImGui::PushID("bus_state");
            for (auto const& btn : STATE_BUTTONS)
            {
                if (&btn != STATE_BUTTONS.data())
                {
                    ImGui::SameLine(0.0f, px(2.0f));
                }
                if (segment(btn.label, session_.isConnected() and (btn.state == bus_state_), stateTip(btn.state), stateLocked()))
                {
                    requestBusState(btn.state);
                }
            }
            ImGui::PopID();
            if (bus_pending_)
            {
                ImGui::SameLine();
                ImGui::AlignTextToFramePadding();
                muted("Changing...");
            }
        }

        // Every operated DS402 drive, including one still in its enable sequence: the commanded
        // enable is what would energize it. Never a generic include: a command on it would
        // replace its runtime target state.
        void disableAllDrives()
        {
            auto& devices = session_.devices();
            for (int i = 0; i < static_cast<int>(devices.size()); ++i)
            {
                auto motor = session_.motor(i);
                if (motor and devices[i].isMotor())
                {
                    motor->disable();
                }
            }
        }

        bool anyDriveEnabled()
        {
            auto snap = session_.snapshot();
            if (not snap)
            {
                return false;
            }
            for (int i = 0; i < static_cast<int>(snap->slaves.size()); ++i)
            {
                if (session_.motor(i) and snap->slaves[i].fb.enabled)
                {
                    return true;
                }
            }
            return false;
        }

        // Esc first closes a popup or leaves a text field.
        static bool stopKey()
        {
            return ImGui::IsKeyPressed(ImGuiKey_Escape, false) and (not ImGui::GetIO().WantTextInput)
               and (not ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel));
        }

        void stopAllDrives()
        {
            char const* reason = nullptr;
            if (not session_.isOperatingAny())
            {
                reason = "The cyclic loop is not running: no drive can be enabled";
            }
            if (button("Stop all drives", Look::stop, reason, "Disable every drive at once (Esc)")
                or (session_.isOperatingAny() and stopKey()))
            {
                disableAllDrives();
            }
        }

        void requestBusState(State target)
        {
            bus_state_        = target;
            bus_pending_      = true;
            bus_disable_sent_ = false;
            bus_stop_sent_    = false;
            bus_preop_sent_   = false;
            bus_mapping_sent_ = false;
            bus_final_sent_   = false;
            bus_error_.clear();
            bus_deadline_ = ImGui::GetTime() + BUS_STATE_TIMEOUT_S;
        }

        void resetBusState()
        {
            bus_state_     = State::PRE_OP;
            bus_pending_   = false;
            auto_included_ = false;
            was_operating_ = false;
            bus_error_.clear();
        }

        State slaveState(int index)
        {
            return static_cast<State>(session_.slaveAlStatus(index) & AL_STATE_MASK);
        }

        // The slaves the requested state applies to: all of them below SAFE-OP, the mapped
        // ones above (the others stay in PRE-OP, outside the cyclic loop).
        bool isTargeted(Device const& device) const
        {
            if ((bus_state_ == State::INIT) or (bus_state_ == State::PRE_OP))
            {
                return true;
            }
            return device.isConfigured();
        }

        // Ends the change once every targeted slave reports the state, or names the ones
        // that went to error or stayed behind.
        void verifyBusState()
        {
            auto& devices = session_.devices();
            std::string behind;
            for (int i = 0; i < static_cast<int>(devices.size()); ++i)
            {
                if (not isTargeted(devices[i]))
                {
                    continue;
                }
                uint8_t const al = session_.slaveAlStatus(i);
                if (al & AL_ERROR_BIT)
                {
                    bus_pending_ = false;
                    bus_error_ = "S" + std::to_string(slaveLabel(i)) + " reports an error in " + stateLabel(al)
                               + ": the bus stopped short of " + toShortString(bus_state_) + ". See its Device page.";
                    return;
                }
                if (slaveState(i) != bus_state_)
                {
                    if (not behind.empty())
                    {
                        behind += ", ";
                    }
                    behind += "S" + std::to_string(slaveLabel(i)) + " in " + stateLabel(al);
                }
            }
            if (behind.empty())
            {
                bus_pending_ = false;
                return;
            }
            if (ImGui::GetTime() > bus_deadline_)
            {
                bus_pending_ = false;
                bus_error_ = std::string("The bus did not reach ") + toShortString(bus_state_) + ": " + behind + ".";
            }
        }

        // Advances a requested bus state one step per frame: every step waits for the session
        // to settle (drives disabled, loop stopped, slaves in PRE-OP, loop running) first.
        void driveBusState()
        {
            if (not bus_pending_)
            {
                return;
            }
            if (bus_final_sent_)
            {
                verifyBusState();
                return;
            }
            if (ImGui::GetTime() > bus_deadline_)
            {
                bus_pending_ = false;
                bus_error_ = std::string("The bus did not reach ") + toShortString(bus_state_)
                           + " in time. Check each slave's state and the Log.";
                return;
            }
            auto& devices = session_.devices();
            int const count = static_cast<int>(devices.size());

            // Below OP no drive may stay energized: disable them all and wait until none reports
            // enabled, before any PDO is held safe or torn down underneath a moving motor.
            if ((bus_state_ != State::OPERATIONAL) and session_.isOperatingAny())
            {
                if (not bus_disable_sent_)
                {
                    disableAllDrives();
                    bus_disable_sent_ = true;
                }
                if (anyDriveEnabled())
                {
                    return;
                }
            }

            if ((bus_state_ == State::INIT) or (bus_state_ == State::PRE_OP))
            {
                if (session_.isOperatingAny())
                {
                    if (not bus_stop_sent_)
                    {
                        session_.backToPreOp();
                        bus_stop_sent_ = true;
                    }
                    return;
                }
                for (int i = 0; i < count; ++i)
                {
                    if (slaveState(i) != bus_state_)
                    {
                        session_.requestSlaveState(i, static_cast<uint8_t>(bus_state_));
                    }
                }
                bus_final_sent_ = true;
                return;
            }

            if (session_.isStoppingOperation())
            {
                return;   // a request now would reach the idle loop: wait for the stop to finish
            }
            if (not session_.isOperatingAny())
            {
                if (bus_mapping_sent_)
                {
                    return;
                }
                bool below_preop = false;
                for (int i = 0; i < count; ++i)
                {
                    State const st = slaveState(i);
                    if ((st != State::PRE_OP) and (st != State::SAFE_OP) and (st != State::OPERATIONAL))
                    {
                        below_preop = true;
                        if (not bus_preop_sent_)
                        {
                            session_.requestSlaveState(i, static_cast<uint8_t>(State::PRE_OP));
                        }
                    }
                }
                if (below_preop)
                {
                    bus_preop_sent_ = true;
                    return;
                }
                int mapped = 0;
                for (auto const& d : devices)
                {
                    if (d.isConfigured())
                    {
                        mapped += 1;
                    }
                }
                if (mapped == 0)
                {
                    bus_pending_ = false;
                    bus_error_ = "Nothing to map: no slave on this bus has process data.";
                    return;
                }
                session_.applyMapping(bus_state_);   // the loop brings each mapped slave there itself
                bus_mapping_sent_ = true;
                return;
            }

            if (not bus_mapping_sent_)
            {
                // The loop already runs. No filter on the observed state: the snapshot can lag,
                // and the loop treats a request for the current state as nothing to do.
                for (int i = 0; i < count; ++i)
                {
                    if (devices[i].isConfigured())
                    {
                        session_.requestSlaveState(i, static_cast<uint8_t>(bus_state_));
                    }
                }
            }
            bus_final_sent_ = true;
        }

        // Every slave with process data takes part in the mapping: include each once per connection.
        // The Device page changes how.
        void includeMappableOnce()
        {
            if (auto_included_ or session_.isOperatingAny())
            {
                return;
            }
            auto& devices = session_.devices();
            if (devices.empty())
            {
                return;
            }
            for (auto& d : devices)
            {
                if (d.isConfigured() or not (d.has_coe or d.sii_pdo))
                {
                    continue;
                }
                if (d.isMotor())
                {
                    d.configureSlave(defaultMotorConfig());
                }
                else
                {
                    d.includeSlave();
                }
            }
            auto_included_ = true;
        }

        void body()
        {
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() - ImGui::GetStyle().ItemSpacing.y);
            float const status = ImGui::GetTextLineHeight() + px(10.0f);
            float height = ImGui::GetContentRegionAvail().y - status;
            if (height < 1.0f)
            {
                height = 1.0f;  // 0 would mean "fill the window" and eat the status bar
            }
            ImGui::BeginChild("##body", ImVec2(0.0f, height), ImGuiChildFlags_None,
                              ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
            rail();
            ImGui::SameLine(0.0f, 0.0f);
            slavePanel();
            ImGui::SameLine(0.0f, 0.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(px(16.0f), px(14.0f)));
            ImGui::BeginChild("##centre", ImVec2(0.0f, 0.0f), ImGuiChildFlags_AlwaysUseWindowPadding);
            ImGui::PopStyleVar();
            centre();
            ImGui::EndChild();
            ImGui::EndChild();
        }

        void rail()
        {
            ImGui::PushStyleColor(ImGuiCol_ChildBg, color::BAR);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(px(6.0f), px(6.0f)));
            ImGui::BeginChild("##rail", ImVec2(px(68.0f), 0.0f), ImGuiChildFlags_AlwaysUseWindowPadding,
                              ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
            ImGui::PopStyleVar();
            ImGui::PopStyleColor();
            char const* needs_bus = nullptr;
            if (not session_.isConnected())
            {
                needs_bus = "Connect to a bus first";
            }
            bool const connect_shown = showingConnect();
            Tone log_badge = Tone::idle;
            if (event_log_.unreadAlerts() > 0)
            {
                log_badge = Tone::warn;
                if (event_log_.unreadErrors() > 0)
                {
                    log_badge = Tone::bad;
                }
            }
            if (railButton("Bus", Icon::bus, (page_ == Page::bus) or connect_shown, Tone::idle))
            {
                page_ = Page::bus;
            }
            if (railButton("Device", Icon::device, (page_ == Page::device) and not connect_shown, Tone::idle, needs_bus))
            {
                page_ = Page::device;
            }
            if (railButton("Clocks", Icon::clock, (page_ == Page::clocks) and not connect_shown, Tone::idle, needs_bus))
            {
                page_ = Page::clocks;
            }
            if (railButton("Log", Icon::log, page_ == Page::log, log_badge))
            {
                page_ = Page::log;
            }
#ifdef __linux__
            float const bottom = ImGui::GetWindowHeight() - px(54.0f) - px(6.0f);
            if (bottom > ImGui::GetCursorPosY())
            {
                ImGui::SetCursorPosY(bottom);
            }
            Tone sim_badge = Tone::idle;
            if (sim_proc_.running())
            {
                sim_badge = Tone::ok;
            }
            if (railButton("Simulator", Icon::simulator, page_ == Page::simulator, sim_badge))
            {
                page_ = Page::simulator;
            }
#endif
            ImGui::EndChild();
        }

        void slavePanel()
        {
            ImGui::PushStyleColor(ImGuiCol_ChildBg, color::PANEL);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(px(10.0f), px(10.0f)));
            ImGui::BeginChild("##slave_panel", ImVec2(px(296.0f), 0.0f), ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
            ImGui::PopStyleVar();
            ImGui::PopStyleColor();
            ImGui::AlignTextToFramePadding();
            muted("SLAVES");
            if (session_.isConnected())
            {
                ImGui::SameLine();
                ImGui::Text("%d", slaveCount());
            }
            char const* rescan_reason = nullptr;
            if (not session_.isConnected())
            {
                rescan_reason = "Connect to a bus first";
            }
            else if (session_.isConnecting())
            {
                rescan_reason = "Connecting";
            }
            ImGui::SameLine();
            alignRight(ImGui::CalcTextSize("Rescan").x + px(14.0f));
            if (smallButton("Rescan", Look::plain, rescan_reason, "Detect the slaves again on this interface"))
            {
                device_panels_.clear();
                resetBusState();
                dropJitter();
                session_.rescan();
            }
            if (session_.isConnected())
            {
                ImGui::BeginChild("##slave_list");
                renderSlaveList();
                ImGui::EndChild();
            }
            else
            {
                note("No bus yet. Pick an interface on the right and connect.");
            }
            ImGui::EndChild();
        }

        void centre()
        {
            // After this frame's Disconnect/Rescan clicks: per-device panels must not survive into
            // the next bus, where the same index can be another slave.
            if (not session_.isConnected())
            {
                device_panels_.clear();
            }
            if (not bus_error_.empty())
            {
                beginBox(Tone::bad);
                ImGui::TextUnformatted(bus_error_.c_str());
                if (smallButton("Dismiss"))
                {
                    bus_error_.clear();
                }
                endBox();
            }
            if (showingConnect())
            {
                ImGui::BeginChild("##connect", ImVec2(std::min(px(760.0f), ImGui::GetContentRegionAvail().x), 0.0f));
                connectPage();
                ImGui::EndChild();
                return;
            }
            switch (page_)
            {
                case Page::bus:
                {
                    busPage();
                    break;
                }
                case Page::device:
                {
                    devicePage();
                    break;
                }
                case Page::clocks:
                {
                    clocksPage();
                    break;
                }
                case Page::log:
                {
                    logPage();
                    break;
                }
                case Page::simulator:
                {
#ifdef __linux__
                    renderSimulator();
#endif
                    break;
                }
            }
        }

        static std::string counted(std::size_t count, char const* what)
        {
            std::string text = std::to_string(count) + " " + what;
            if (count != 1)
            {
                text += "s";
            }
            return text;
        }

        static void statusSeparator()
        {
            ImGui::SameLine(0.0f, px(10.0f));
            ImGui::PushStyleColor(ImGuiCol_Text, color::LINE);
            ImGui::TextUnformatted("|");
            ImGui::PopStyleColor();
            ImGui::SameLine(0.0f, px(10.0f));
        }

        // Health at a glance: bus, slaves, cycle, clocks, and the unread warnings and errors in the corner.
        void statusBar()
        {
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() - ImGui::GetStyle().ItemSpacing.y);
            ImGui::PushStyleColor(ImGuiCol_ChildBg, color::BAR);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(px(10.0f), px(5.0f)));
            ImGui::BeginChild("##status", ImVec2(0.0f, 0.0f), ImGuiChildFlags_AlwaysUseWindowPadding,
                              ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
            ImGui::PopStyleVar();
            ImGui::PopStyleColor();
            Tone tone = Tone::idle;
            std::string state = "Not connected";
            if (session_.isConnecting())
            {
                tone  = Tone::busy;
                state = "Connecting";
            }
            else if (session_.isConnected())
            {
                tone  = busTone();
                state = busStateText() + "  " + session_.interfaceName();
            }
            dot(tone);
            ImGui::SameLine();
            ImGui::TextUnformatted(state.c_str());
            if (session_.isConnected())
            {
                std::string slaves = slaveCountText();
                if (bus_lost_)
                {
                    slaves += ", state unknown";
                }
                else
                {
                    slaves += ", " + std::to_string(slavesWith(AL_STATE_MASK | AL_ERROR_BIT, State::OPERATIONAL)) + " in OP";
                    int const errors = slavesWith(AL_ERROR_BIT, AL_ERROR_BIT);
                    if (errors > 0)
                    {
                        slaves += ", " + std::to_string(errors) + " in error";
                    }
                }
                statusSeparator();
                muted(slaves.c_str());
                statusSeparator();
                muted(("cycle " + std::to_string(cycle_ms_) + " ms").c_str());
                statusSeparator();
                DcState const dc = dcState();
                ImGui::SetCursorPosY(ImGui::GetCursorPosY() - px(1.0f));
                if (pill(dc.text, dc.tone, true))
                {
                    page_ = Page::clocks;
                }
                ImGui::SetItemTooltip("Open Clocks");
            }

            std::size_t const errors   = event_log_.unreadErrors();
            std::size_t const warnings = event_log_.unreadAlerts() - errors;
            std::string corner;
            Tone corner_tone = Tone::warn;
            if (errors > 0)
            {
                corner_tone = Tone::bad;
                corner = counted(errors, "error");
            }
            if (warnings > 0)
            {
                if (not corner.empty())
                {
                    corner += ", ";
                }
                corner += counted(warnings, "warning");
            }
            if (not corner.empty())
            {
                ImGui::SameLine();
                alignRight(ImGui::CalcTextSize(corner.c_str()).x + px(18.0f));
                ImGui::SetCursorPosY(ImGui::GetCursorPosY() - px(1.0f));
                if (pill(corner.c_str(), corner_tone, true))
                {
                    page_ = Page::log;
                }
                ImGui::SetItemTooltip("Open the Log");
            }
            ImGui::EndChild();
        }

        // Connection state lives in the status bar; the menu bar is the title.
        void renderMenuBar()
        {
            if (not ImGui::BeginMenuBar())
            {
                return;
            }
            bool const about = ImGui::MenuItem("KickUI");
            ImGui::SetItemTooltip("About KickUI: licenses");
            ImGui::EndMenuBar();
            if (about)
            {
                ImGui::OpenPopup("About KickUI");
            }
            gui::renderAbout("About KickUI");
        }

#ifdef __linux__
        void launchSimulator()
        {
            sim_error_.clear();
            // The launch unlinks the tap shm, which would desync a live session
            // sharing it.
            if (session_.isConnected() or session_.isConnecting())
            {
                sim_error_ = "disconnect before launching a simulator";
                return;
            }
            if (not sim_proc_.launch(scene_, sim_error_))
            {
                return;
            }
            // Point the connection selector at the simulator so the next click is
            // just "Connect" (instead of leaving it on the first NIC, e.g. lo).
            auto const& ifs = session_.interfaces();
            for (int i = 0; i < static_cast<int>(ifs.size()); ++i)
            {
                if (ifs[i].name == "tap:client") { iface_index_ = i; break; }
            }
        }

        void stopSimulator()
        {
            if (not sim_proc_.running()) { return; }
            // Release the bus before killing the tap peer (same reason as ~Shell):
            // a live session on this sim must not keep cycling once the tap is gone.
            if (session_.isConnected() or session_.isConnecting())
            {
                session_.disconnect();
            }
            sim_proc_.stop();
            onSimGone();
        }

        void reapSimulator()
        {
            if (sim_proc_.reap())
            {
                sim_error_ = "simulator exited (check the binary/config path)";
                onSimGone();
            }
        }

        // Drain the simulator's return stream once per frame and dispatch each
        // message on its type. Runs even when the panel is collapsed so the ring
        // never backs up (which would otherwise stall command acks).
        void pollSimulator()
        {
            sim::ControlEvent ev;
            while (sim_proc_.nextEvent(ev))
            {
                if (ev.type == sim::ControlEvent::Type::FrameStats)
                {
                    sim_last_stats_ = ev.payload.stats;
                    sim_has_stats_  = true;
                    sim_avg_history_.push_back(static_cast<float>(ev.payload.stats.avg_ns) / 1000.0f);
                    constexpr size_t MAX_SAMPLES = 240;
                    if (sim_avg_history_.size() > MAX_SAMPLES)
                    {
                        sim_avg_history_.erase(sim_avg_history_.begin(),
                            sim_avg_history_.end() - MAX_SAMPLES);
                    }
                }
                // SetLinkAck: draining it is what matters (keeps the ring clear);
                // the editor already tracks broken links optimistically.
            }
        }

        // Live frame-timing of the running simulator: min/max/avg of the last
        // window plus a sparkline of the per-window average over time.
        void simTiming(float width)
        {
            beginCard("##sim_timing", width);
            muted("Frame timing");
            if (not sim_has_stats_)
            {
                note("Measured while the simulator serves frames.");
                endCard();
                return;
            }
            double const min_us = sim_last_stats_.min_ns / 1000.0;
            double const max_us = sim_last_stats_.max_ns / 1000.0;
            row("Average");
            ImGui::Text("%.1f us", sim_last_stats_.avg_ns / 1000.0);
            row("Min / max");
            ImGui::Text("%.1f / %.1f us", min_us, max_us);
            row("Jitter");
            ImGui::Text("+/- %.1f us", (max_us - min_us) / 2.0);
            if (not sim_avg_history_.empty())
            {
                ImGui::PlotLines("##sim_avg", sim_avg_history_.data(), static_cast<int>(sim_avg_history_.size()),
                                 0, nullptr, FLT_MAX, FLT_MAX, ImVec2(-FLT_MIN, px(40.0f)));
            }
            endCard();
        }

        void loadScene(std::string const& path)
        {
            std::snprintf(sim_scene_path_, sizeof(sim_scene_path_), "%s", path.c_str());
            sim_scene_ok_ = scene_.load(sim_scene_path_, sim_scene_msg_);
            scene_dirty_  = scene_dirty_ and not sim_scene_ok_;
            sim_graph_.clearMessage();
        }

        void saveScene()
        {
            sim_scene_ok_ = scene_.save(sim_scene_path_, sim_scene_msg_);
            scene_dirty_  = scene_dirty_ and not sim_scene_ok_;
        }

        void sceneCard(bool running)
        {
            beginCard("##scene");
            muted("Scene");
            ImGui::SameLine();
            std::string ring = "Cable redundancy off";
            ImU32 ink = color::MUTED;
            if (scene_.redundant())
            {
                ring = "Cable redundancy: ring closed on S" + std::to_string(scene_.ring_slave) + " port " + std::to_string(scene_.ring_port);
                ink  = color::OK;
            }
            ImGui::TextColored(vec(ink), "%s", ring.c_str());

            std::string name = std::filesystem::path(sim_scene_path_).filename().string();
            if (scene_dirty_)
            {
                name += ", unsaved changes";
            }
            ImGui::SameLine();
            alignRight(ImGui::CalcTextSize(name.c_str()).x + ImGui::CalcTextSize("Load...SaveSave as...").x + px(42.0f) + 3.0f * ImGui::GetStyle().ItemSpacing.x);
            ImU32 name_ink = color::MUTED;
            if (scene_dirty_)
            {
                name_ink = color::WARN;
            }
            ImGui::TextColored(vec(name_ink), "%s", name.c_str());
            ImGui::SetItemTooltip("%s", sim_scene_path_);
            char const* locked = nullptr;
            if (running or session_.isConnected() or session_.isConnecting())
            {
                locked = "Stop the simulator and disconnect first: another scene would not match the running one";
            }
            ImGui::SameLine();
            if (smallButton("Load...", Look::plain, locked))
            {
                auto const chosen = pfd::open_file("Load a simulator scene", dialogStartDir(sim_scene_path_),
                                                   {"Scene files", "*.txt", "All files", "*"}).result();
                if (not chosen.empty())
                {
                    loadScene(relativeToCwd(chosen[0]));
                }
            }
            ImGui::SameLine();
            if (smallButton("Save"))
            {
                saveScene();
            }
            ImGui::SameLine();
            if (smallButton("Save as..."))
            {
                std::string const chosen = pfd::save_file("Save the simulator scene", dialogStartDir(sim_scene_path_) + "/" + std::filesystem::path(sim_scene_path_).filename().string(),
                                                          {"Scene files", "*.txt", "All files", "*"}).result();
                if (not chosen.empty())
                {
                    std::snprintf(sim_scene_path_, sizeof(sim_scene_path_), "%s", relativeToCwd(chosen).c_str());
                    saveScene();
                }
            }
            if (not sim_scene_msg_.empty())
            {
                ImVec4 shade = COLOR_GREEN;
                if (not sim_scene_ok_)
                {
                    shade = COLOR_RED;
                }
                ImGui::TextColored(shade, "%s", sim_scene_msg_.c_str());
            }

            if (sim_graph_.render(scene_, simHooks()))
            {
                scene_dirty_ = true;
                sim_scene_msg_.clear();
            }
            endCard();
        }

        void slavesCard(bool running, float width)
        {
            beginCard("##sim_slaves", width);
            char const* locked = nullptr;
            if (running)
            {
                locked = "Stop the simulator to change its slaves";
            }
            ImGui::BeginDisabled(running);
            std::vector<int> const ports = scene_.assignedPorts();
            if (ImGui::BeginTable("##slaves", 3, ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingFixedFit))
            {
                ImGui::TableSetupColumn("Slave");
                ImGui::TableSetupColumn("Configuration", ImGuiTableColumnFlags_WidthStretch);
                ImGui::TableSetupColumn("Plugged into", ImGuiTableColumnFlags_WidthFixed, px(120.0f));
                ImGui::TableHeadersRow();
                for (int i = 0; i < static_cast<int>(scene_.slaves.size()); ++i)
                {
                    SimSlave& s = scene_.slaves[i];
                    ImGui::PushID(i);
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::AlignTextToFramePadding();
                    ImGui::Text("S%d", i);
                    ImGui::TableNextColumn();
                    ImGui::SetNextItemWidth(-px(34.0f));
                    if (ImGui::InputText("##config", s.config, sizeof(s.config)))
                    {
                        scene_dirty_ = true;
                    }
                    ImGui::SetItemTooltip("%s", s.config);
                    ImGui::SameLine();
                    if (ImGui::Button("..."))
                    {
                        auto const chosen = pfd::open_file("Select slave config", dialogStartDir(s.config),
                                                           {"Slave config", "*.json", "All files", "*"}).result();
                        if (not chosen.empty())
                        {
                            std::snprintf(s.config, sizeof(s.config), "%s", relativeToCwd(chosen[0]).c_str());
                            scene_dirty_ = true;
                        }
                    }
                    ImGui::TableNextColumn();
                    ImGui::AlignTextToFramePadding();
                    if (s.parent == SimSlave::UNPLUGGED)
                    {
                        ImGui::TextColored(COLOR_YELLOW, "unplugged");
                    }
                    else if (s.parent == SimSlave::MASTER)
                    {
                        ImGui::TextUnformatted("Master");
                    }
                    else
                    {
                        ImGui::Text("S%d port %d", s.parent, ports[i]);
                    }
                    if (s.entry_port != 0)
                    {
                        ImGui::TextColored(COLOR_YELLOW, "by its port %d", s.entry_port);
                    }
                    ImGui::PopID();
                }
                ImGui::EndTable();
            }
            ImGui::EndDisabled();

            // A new slave chains off the last one that has a free port.
            int parent = -1;
            for (int p = static_cast<int>(scene_.slaves.size()) - 1; (p >= 0) and (parent < 0); --p)
            {
                if (scene_.freePort(p) >= 0)
                {
                    parent = p;
                }
            }
            char const* add_reason = locked;
            if ((add_reason == nullptr) and (parent < 0))
            {
                add_reason = "No slave has a free port left";
            }
            if (smallButton("Add slave", Look::plain, add_reason, "At the end of the line. Right click the scene to add one unplugged"))
            {
                SimSlave added;
                std::snprintf(added.config, sizeof(added.config), "%s", scene_.slaves.back().config);
                added.parent      = parent;
                added.parent_port = scene_.freePort(parent);
                scene_.slaves.push_back(added);
                scene_dirty_ = true;
            }
            ImGui::SameLine();
            char const* remove_reason = locked;
            if ((remove_reason == nullptr) and (scene_.slaves.size() <= 1))
            {
                remove_reason = "A scene has at least one slave";
            }
            if (smallButton("Remove last", Look::plain, remove_reason))
            {
                scene_.remove(static_cast<int>(scene_.slaves.size()) - 1);
                scene_dirty_ = true;
            }
            endCard();
        }

        void renderSimulator()
        {
            bool const running = sim_proc_.running();
            heading("Simulator");
            ImGui::SameLine();
            if (running)
            {
                pill("Running", Tone::ok);
                ImGui::SetItemTooltip("Process %d", sim_proc_.pid());
            }
            else
            {
                pill("Stopped", Tone::idle);
            }
            ImGui::SameLine();
            alignRight(ImGui::CalcTextSize("Launch simulator").x + 2.0f * ImGui::GetStyle().FramePadding.x);
            if (running)
            {
                if (button("Stop simulator", Look::stop))
                {
                    stopSimulator();
                }
            }
            else
            {
                std::string why = scene_.launchable();
                if (session_.isConnected() or session_.isConnecting())
                {
                    why = "Disconnect from the bus first";
                }
                char const* reason = nullptr;
                if (not why.empty())
                {
                    reason = why.c_str();
                }
                if (button("Launch simulator", Look::go, reason))
                {
                    launchSimulator();
                }
            }
            note("An emulated bus with no hardware. Connect to it through the tap:client interface.");
            if (not sim_error_.empty())
            {
                beginBox(Tone::bad);
                ImGui::TextUnformatted(sim_error_.c_str());
                endBox();
            }

            sceneCard(running);
            float const gap = px(14.0f);
            float const total = ImGui::GetContentRegionAvail().x;
            float const left = (total - gap) * 0.66f;
            slavesCard(running, left);
            ImGui::SameLine(0.0f, gap);
            simTiming(total - gap - left);
        }
#endif

        // The simulator just died (stopped or crashed). The tap is shared memory,
        // so the master sees no socket error -- its frames simply stop being
        // answered, and per-slave state goes stale. Flag it so the slaves render
        // greyed (state unknown) while the link stays up, rather than silently
        // showing a stale state as if it were live.
        void onSimGone()
        {
            sim_has_stats_ = false;
            sim_avg_history_.clear();
            if (session_.isConnected() and (session_.interfaceName().rfind("tap:", 0) == 0))
            {
                sim_gone_ = true;
            }
        }

        // The second interface of the ring, empty without redundancy. A redundant simulator
        // exposes its second port on the default tap_redundant pair.
        std::string redundantPort() const
        {
            auto const& ifaces = session_.interfaces();
            if ((iface_index_ < 0) or (iface_index_ >= static_cast<int>(ifaces.size())))
            {
                return "";
            }
            if (ifaces[iface_index_].name == "tap:client")
            {
                if (scene_.redundant())
                {
                    return "tap:client";
                }
                return "";
            }
            if (redundant_iface_ == ifaces[iface_index_].name)
            {
                return "";
            }
            return redundant_iface_;
        }

        void connectPage()
        {
            pageHeader("Connect to a bus", "Pick the interface of the EtherCAT bus, then connect.");

            auto const& ifaces = session_.interfaces();
            bool const has_iface = (iface_index_ >= 0) and (iface_index_ < static_cast<int>(ifaces.size()));

            ImGui::Spacing();
            float const line   = ImGui::GetTextLineHeight();
            float const height = 2.0f * line + px(12.0f);
            for (int i = 0; i < static_cast<int>(ifaces.size()); ++i)
            {
                NetworkInterface const& nif = ifaces[i];
                ImGui::PushID(i);
                bool const selected = (i == iface_index_);
                ImVec2 const at = ImGui::GetCursorScreenPos();
                float const width = ImGui::GetContentRegionAvail().x;
                if (ImGui::Selectable("##iface", selected, ImGuiSelectableFlags_None, ImVec2(width, height)))
                {
                    iface_index_ = i;
                }

                ImDrawList* drawing = ImGui::GetWindowDrawList();
                ImVec2 const end(at.x + width, at.y + height);
                drawing->AddRect(at, end, color::LINE, px(6.0f));
                float const ring = px(7.0f);
                ImVec2 const centre_dot(at.x + px(16.0f), at.y + height / 2.0f);
                ImU32 ring_color = color::DIM;
                if (selected)
                {
                    ring_color = color::ACCENT;
                    drawing->AddCircleFilled(centre_dot, ring - px(3.0f), color::ACCENT);
                }
                drawing->AddCircle(centre_dot, ring, ring_color, 0, px(2.0f));

                std::string name = nif.name;
                std::string const& description = nif.description;
                int found = session_.detectResult(nif.name);
                std::string result;
#ifdef __linux__
                // Not probed: that would take one of the two ends of the tap. The simulator tells.
                if (nif.name == "tap:client")
                {
                    result = "Simulator stopped";
                    if (sim_proc_.running())
                    {
                        found = static_cast<int>(scene_.slaves.size());
                    }
                }
#endif
                Tone tone = Tone::idle;
                if (found > 0)
                {
                    result = "EtherCAT, " + counted(static_cast<std::size_t>(found), "slave");
                    tone = Tone::ok;
                }
                else if (found == 0)
                {
                    result = "No EtherCAT";
                }
                float text_end = end.x - px(12.0f);
                if (not result.empty())
                {
                    text_end -= ImGui::CalcTextSize(result.c_str()).x + px(18.0f) + px(12.0f);
                }
                float const text_x = at.x + px(34.0f);
                ImVec4 const clip(text_x, at.y, text_end, end.y);
                float name_y = at.y + px(6.0f);
                if (description.empty())
                {
                    name_y = at.y + (height - line) / 2.0f;
                }
                drawing->AddText(nullptr, 0.0f, ImVec2(text_x, name_y), color::INK, name.c_str(), nullptr, 0.0f, &clip);
                drawing->AddText(nullptr, 0.0f, ImVec2(text_x, at.y + px(6.0f) + line), color::MUTED, description.c_str(), nullptr, 0.0f, &clip);
                if (not result.empty())
                {
                    float const pill_width = ImGui::CalcTextSize(result.c_str()).x + px(18.0f);
                    ImVec2 const back = ImGui::GetCursorScreenPos();
                    ImGui::SetCursorScreenPos(ImVec2(end.x - pill_width - px(12.0f), at.y + (height - line - px(2.0f)) / 2.0f));
                    pill(result.c_str(), tone);
                    ImGui::SetCursorScreenPos(back);
                }
                ImGui::PopID();
            }
            if (ifaces.empty())
            {
                note("No network interface found. Refresh the list.");
            }

            ImGui::Spacing();
            std::string const redundant = redundantPort();
            ImGui::BeginDisabled(session_.isConnecting());
            beginCard("##connect_options");
            row("Bus cycle (ms)");
            ImGui::SetNextItemWidth(px(120.0f));
            ImGui::InputInt("##cycle", &cycle_ms_);
            if (cycle_ms_ < 1)
            {
                cycle_ms_ = 1;
            }
            row("Distributed clocks");
            ImGui::Checkbox("Sync slaves on SYNC0", &dc_enable_);
            row("Redundant port");
            if (has_iface and (ifaces[iface_index_].name == "tap:client"))
            {
                ImGui::AlignTextToFramePadding();
                if (redundant.empty())
                {
                    ImGui::TextUnformatted("None");
                }
                else
                {
                    ImGui::TextUnformatted(redundant.c_str());
                }
                ImGui::SameLine();
                muted("from the simulator scene");
            }
            else
            {
                char const* shown = "None";
                if (not redundant.empty())
                {
                    shown = redundant.c_str();
                }
                ImGui::SetNextItemWidth(px(220.0f));
                if (ImGui::BeginCombo("##redundant", shown))
                {
                    if (ImGui::Selectable("None", redundant.empty()))
                    {
                        redundant_iface_.clear();
                    }
                    for (int i = 0; i < static_cast<int>(ifaces.size()); ++i)
                    {
                        std::string const& name = ifaces[i].name;
                        if ((i == iface_index_) or (name == "tap:client"))
                        {
                            continue;
                        }
                        if (ImGui::Selectable(name.c_str(), name == redundant))
                        {
                            redundant_iface_ = name;
                        }
                    }
                    ImGui::EndCombo();
                }
                ImGui::SetItemTooltip("Second network port wired to the end of the line: the bus survives one broken cable");
            }
            endCard();
            ImGui::EndDisabled();

            char const* connect_reason = nullptr;
            if (not has_iface)
            {
                connect_reason = "No interface: refresh the list";
            }
            else if (session_.isConnecting())
            {
                connect_reason = "Connecting";
            }
            char const* probe_reason = nullptr;
            if (session_.isConnecting())
            {
                probe_reason = "Connecting";
            }
            else if (session_.isDetecting())
            {
                probe_reason = "Probing";
            }
            char const* refresh_reason = nullptr;
            if (session_.isConnecting())
            {
                refresh_reason = "Connecting";
            }

            ImGui::Spacing();
            if (button("Connect", Look::primary, connect_reason))
            {
                session_.setDcConfig(dc_enable_, cycle_ms_);
                session_.setRedundancy(redundant);
                session_.connect(ifaces[iface_index_].name);
            }
            ImGui::SameLine();
            if (button("Probe", Look::plain, probe_reason,
                       "Probe each interface for an EtherCAT network\n"
                       "(broadcast read; the answer count is the number of slaves)"))
            {
                session_.detectNetworks();
                detect_was_running_ = true;
            }
            ImGui::SameLine();
            if (button("Refresh", Look::plain, refresh_reason, "List the network interfaces again"))
            {
                session_.refreshInterfaces();
            }
            if (session_.isDetecting())
            {
                ImGui::SameLine();
                ImGui::AlignTextToFramePadding();
                muted("Probing...");
            }
            else
            {
                std::string detect_status = session_.detectStatus();
                if (not detect_status.empty())
                {
                    note(detect_status.c_str());
                }
            }

            ImGui::Spacing();
            std::string status = session_.status();
            if (not status.empty())
            {
                note(status.c_str());
            }
            std::string conn_error = session_.error();
            if (not conn_error.empty())
            {
                beginBox(Tone::bad);
                ImGui::TextUnformatted(conn_error.c_str());
                endBox();
            }
        }

        void renderSlaveList()
        {
            auto& slaves = session_.devices();
            if (slaves.empty())
            {
                note("No slaves found on this interface.");
                return;
            }

            // A fixed column keeps the state pills aligned across rows.
            if (not ImGui::BeginTable("##slaves", 2, ImGuiTableFlags_SizingFixedFit))
            {
                return;
            }
            ImGui::TableSetupColumn("##name",  ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn("##state", ImGuiTableColumnFlags_WidthFixed, px(84.0f));

            float const line   = ImGui::GetTextLineHeight();
            float const height = 2.0f * line + px(6.0f);
            for (int i = 0; i < static_cast<int>(slaves.size()); ++i)
            {
                Device& slave = slaves[i];
                ImGui::TableNextRow(ImGuiTableRowFlags_None, height);
                ImGui::PushID(i);

                ImGui::TableSetColumnIndex(0);
                ImVec2 const at = ImGui::GetCursorScreenPos();
                bool const current = (page_ == Page::device) and (i == session_.selected());
                if (ImGui::Selectable("##row", current, ImGuiSelectableFlags_SpanAllColumns, ImVec2(0.0f, height - px(2.0f))))
                {
                    session_.select(i);
                    page_ = Page::device;
                }
                if (slave.is_emulated)
                {
                    ImGui::SetItemTooltip("Device emulation (no PDI application):\n"
                                          "AL status mirrors AL control, the error bit is\n"
                                          "the echoed ack request and is filtered out.");
                }
                std::string kind;
                auto add = [&kind](char const* part)
                {
                    if (not kind.empty())
                    {
                        kind += ", ";
                    }
                    kind += part;
                };
                if (slave.isMotor())
                {
                    add("DS402 drive");
                }
                else
                {
                    if (slave.has_coe)
                    {
                        add("CoE");
                    }
                    if (slave.has_foe)
                    {
                        add("FoE");
                    }
                    if (slave.has_eoe)
                    {
                        add("EoE");
                    }
                }
                if (kind.empty() and slave.sii_pdo)
                {
                    add("Process data");
                }
                if (kind.empty())
                {
                    add("No mailbox");
                }
                if (slave.is_emulated)
                {
                    kind += ", emulated";
                }
                std::string const label = "S" + std::to_string(slaveLabel(i)) + "  " + slave.name;
                ImDrawList* drawing = ImGui::GetWindowDrawList();
                float const text_x = at.x + px(4.0f);
                float const top    = at.y + px(2.0f);
                float const room   = ImGui::GetContentRegionAvail().x - px(8.0f);
                drawing->AddText(ImVec2(text_x, top), color::INK, elided(label.c_str(), room).c_str());
                drawing->AddText(ImVec2(text_x, top + line), color::MUTED, elided(kind.c_str(), room).c_str());

                ImGui::TableSetColumnIndex(1);
                ImGui::SetCursorPosY(ImGui::GetCursorPosY() + (height - line - px(2.0f)) / 2.0f);
                uint8_t al = session_.slaveAlStatus(i);
                char const* state = stateLabel(al);
                if (bus_lost_)
                {
                    state = "unknown";
                }
                pill(state, esmTone(al, bus_lost_));

                ImGui::PopID();
            }
            ImGui::EndTable();
        }

        void tile(char const* label, char const* value, ImU32 ink = color::INK)
        {
            beginBox(Tone::idle);
            muted(label);
            ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 1.6f);
            ImGui::PushStyleColor(ImGuiCol_Text, ink);
            ImGui::TextUnformatted(value);
            ImGui::PopStyleColor();
            ImGui::PopFont();
            endBox();
        }

        SimHooks simHooks()
        {
            SimHooks hooks;
#ifdef __linux__
            if (sim_proc_.running())
            {
                hooks.running         = true;
                hooks.broken_links    = &sim_proc_.brokenLinks();
                hooks.set_link_broken = [this](int a, int b, bool broken)
                {
                    sim_proc_.setLinkBroken(a, b, broken);
                };
            }
#endif
            return hooks;
        }

        void busPage()
        {
            TopologyView::Context const topology{session_, scene_, [this](int i) { return slaveLabel(i); },
                                                 [this](int i) { session_.select(i); page_ = Page::device; }, bus_lost_, stateLocked(), simHooks()};
            heading("Bus topology");
            ImGui::SameLine();
            topo_view_.buttons(topology);
            note("What the master sees from each slave's port links. Click a slave to open it.");
            auto snap = session_.snapshot();

            if (bus_lost_)
            {
                beginBox(Tone::bad);
                ImGui::TextUnformatted("Bus communication lost: the slaves stopped answering (simulator stopped or cable down). Every drive is disabled.");
                endBox();
            }

            int in_op = 0;
            int in_error = 0;
            uint64_t lost = 0;
            std::array<int, 4> per_state{0, 0, 0, 0};
            int in_boot = 0;
            if (snap and (not bus_lost_))
            {
                for (SlaveSnapshot const& s : snap->slaves)
                {
                    State const st = static_cast<State>(s.al_status & AL_STATE_MASK);
                    if (st == State::INIT)        { per_state[0] += 1; }
                    if (st == State::PRE_OP)      { per_state[1] += 1; }
                    if (st == State::SAFE_OP)     { per_state[2] += 1; }
                    if (st == State::OPERATIONAL) { per_state[3] += 1; }
                    if (st == State::BOOT)        { in_boot += 1; }
                    if (st == State::OPERATIONAL)
                    {
                        in_op += 1;
                    }
                    if (s.al_status & AL_ERROR_BIT)
                    {
                        in_error += 1;
                    }
                }
            }

            if (snap)
            {
                for (Link const& link : linksOf(*snap))
                {
                    lost += link.lost;
                }
            }

            if (ImGui::BeginTable("##tiles", 5, ImGuiTableFlags_SizingStretchSame))
            {
                char value[32];
                ImGui::TableNextColumn();
                tile("Slaves", std::to_string(slaveCount()).c_str());
                ImGui::TableNextColumn();
                std::string op = std::to_string(in_op);
                std::string error = std::to_string(in_error);
                if (bus_lost_)
                {
                    op    = "-";
                    error = "-";
                }
                tile("In OP", op.c_str());
                ImGui::TableNextColumn();
                ImU32 error_ink = color::INK;
                if (in_error > 0)
                {
                    error_ink = color::BAD;
                }
                tile("In error", error.c_str(), error_ink);
                ImGui::TableNextColumn();
                std::snprintf(value, sizeof(value), "%llu", static_cast<unsigned long long>(lost));
                ImU32 lost_ink = color::INK;
                if (lost > 0)
                {
                    lost_ink = color::WARN;
                }
                tile("Lost links", value, lost_ink);
                ImGui::TableNextColumn();
                std::snprintf(value, sizeof(value), "%d ms", cycle_ms_);
                tile("Cycle", value);
                ImGui::EndTable();
            }

            esmLadder(per_state);
            if (in_boot > 0)
            {
                char boot[96];
                std::snprintf(boot, sizeof(boot), "%d slave(s) in BOOT, the bootloader state for firmware updates.", in_boot);
                note(boot);
            }

            topo_view_.render(topology);
            links(snap);
        }

        void esmLadder(std::array<int, 4> const& per_state)
        {
            struct Step
            {
                char const* name;
                char const* allows;
                char const* before;     // what the master does to get there
                ImU32 ink;
                Tone tone;
            };
            static constexpr std::array<Step, 4> STEPS{{
                {"INIT",    "Registers only",             nullptr,                                                color::INIT,   Tone::idle},
                {"PRE-OP",  "Mailbox: SDO, FoE",          "Mailbox sync managers (SM0/SM1)",                      color::ACCENT, Tone::busy},
                {"SAFE-OP", "Inputs valid, outputs safe", "PDO mapping, SM2/SM3, FMMUs, DC; cyclic loop starts",  color::WARN,   Tone::warn},
                {"OP",      "Outputs applied",            "Outputs valid",                                        color::OK,     Tone::ok},
            }};
            beginCard("##esm_card");
            muted("EtherCAT state machine");
            char const* aside = "What each state allows, and what the master does on the way up";
            ImGui::SameLine();
            alignRight(ImGui::CalcTextSize(aside).x);
            muted(aside);
            int highest = -1;
            for (int i = 0; i < 4; ++i)
            {
                if (per_state[i] > 0)
                {
                    highest = i;
                }
            }
            if (ImGui::BeginTable("##esm", 7, ImGuiTableFlags_SizingStretchProp))
            {
                for (int i = 0; i < 4; ++i)
                {
                    if (i > 0)
                    {
                        ImGui::TableSetupColumn(nullptr, ImGuiTableColumnFlags_WidthStretch);
                    }
                    ImGui::TableSetupColumn(nullptr, ImGuiTableColumnFlags_WidthFixed, px(136.0f));
                }
                for (int i = 0; i < 4; ++i)
                {
                    Step const& step = STEPS[i];
                    ImGui::TableNextColumn();
                    if (step.before != nullptr)
                    {
                        ImU32 line = color::LINE;
                        if (highest >= i)
                        {
                            line = step.ink;
                        }
                        ImVec2 const at = ImGui::GetCursorScreenPos();
                        float const y = at.y + px(8.0f) + ImGui::GetTextLineHeight() / 2.0f;
                        ImGui::GetWindowDrawList()->AddLine(ImVec2(at.x - px(4.0f), y), ImVec2(at.x + ImGui::GetContentRegionAvail().x + px(4.0f), y), line, px(2.0f));
                        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + ImGui::GetTextLineHeight() + px(10.0f));
                        ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 0.85f);
                        note(step.before);
                        ImGui::PopFont();
                        ImGui::TableNextColumn();
                    }
                    Tone tone = Tone::idle;
                    if (per_state[i] > 0)
                    {
                        tone = step.tone;
                    }
                    beginBox(tone);
                    dot(step.ink);
                    ImGui::SameLine();
                    ImGui::TextUnformatted(step.name);
                    if (per_state[i] > 0)
                    {
                        ImGui::SameLine();
                        muted(counted(static_cast<std::size_t>(per_state[i]), "slave").c_str());
                    }
                    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 0.85f);
                    muted(step.allows);
                    ImGui::PopFont();
                    endBox();
                }
                ImGui::EndTable();
            }
            endCard();
        }

        struct LinkEnd
        {
            int slave;
            int port;
        };

        struct Link
        {
            std::string          name;
            LinkState            state;
            std::vector<LinkEnd> ends;
            std::uint64_t        lost;  // both ends see the same loss: the larger count, not the sum
        };

        std::string portName(LinkEnd end)
        {
            return "S" + std::to_string(slaveLabel(end.slave)) + " port " + std::to_string(end.port);
        }

        // One entry per cable, as the slaves on both ends report it.
        std::vector<Link> linksOf(BusSnapshot const& snap)
        {
            std::vector<Link> links;
            std::vector<std::array<bool, 4>> shown(snap.slaves.size(), {false, false, false, false});
            auto add = [&](std::string const& name, LinkState state, std::vector<LinkEnd> const& ends)
            {
                std::uint64_t lost = 0;
                for (LinkEnd const& end : ends)
                {
                    shown[end.slave][end.port] = true;
                    lost = std::max<std::uint64_t>(lost, snap.slaves[end.slave].stats.lost_total[end.port]);
                }
                links.push_back({name, state, ends, lost});
            };

            // Topology nodes are aligned with the slaves.
            TopologyInfo const& topo = snap.topology;
            for (int i = 0; i < static_cast<int>(std::min(topo.nodes.size(), snap.slaves.size())); ++i)
            {
                std::vector<LinkEnd> ends{{i, std::max(topo.routing.upstream[i], 0)}};
                int const parent = parentIndex(topo, i);
                if (parent >= 0)
                {
                    ends.push_back({parent, topo.routing.parent_port[i]});
                }
                add(cableName(topo, i, [this](int slave) { return slaveLabel(slave); }), linkState(topo, i), ends);
            }

            // Ports out of the tree with something to tell: the return of a redundancy ring, an unplugged cable.
            for (int i = 0; i < static_cast<int>(snap.slaves.size()); ++i)
            {
                SlaveSnapshot const& s = snap.slaves[i];
                for (int p = 0; p < 4; ++p)
                {
                    bool const ring = (i == topo.routing.ring_node) and (p == topo.routing.ring_port);
                    if (not shown[i][p] and (ring or s.port_com[p] or (s.stats.lost_total[p] > 0) or (s.stats.rxerr_total[p] > 0)))
                    {
                        LinkState state = LinkState::down;
                        std::string name = portName({i, p});
                        if (s.port_com[p])
                        {
                            state = LinkState::up;
                        }
                        if (ring)
                        {
                            name = "Master RED - " + name;
                        }
                        add(name, state, {{i, p}});
                    }
                }
            }
            return links;
        }

        void links(std::shared_ptr<const BusSnapshot> const& snap)
        {
            if (not snap or snap->slaves.empty())
            {
                return;
            }
            beginCard("##links_card");
            muted("Links");
            char const* aside = "Counters since connect, read from each slave";
            ImGui::SameLine();
            alignRight(ImGui::CalcTextSize(aside).x + ImGui::CalcTextSize("Reset counters").x + px(14.0f) + ImGui::GetStyle().ItemSpacing.x);
            muted(aside);
            ImGui::SameLine();
            if (smallButton("Reset counters", Look::plain, nullptr,
                            "Totals accumulate here; the slaves' own counters clear themselves before they saturate"))
            {
                session_.clearErrorCounters();
            }
            if (not ImGui::BeginTable("##links", 4, ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp))
            {
                endCard();
                return;
            }
            ImGui::TableSetupColumn("Link", ImGuiTableColumnFlags_WidthStretch, 3.0f);
            ImGui::TableSetupColumn("Status");
            ImGui::TableSetupColumn("Lost");
            ImGui::TableSetupColumn("RX errors");
            ImGui::TableHeadersRow();

            for (Link const& link : linksOf(*snap))
            {
                std::uint64_t errors = 0;
                char const* at_least = "";
                std::string detail;
                for (LinkEnd const& end : link.ends)
                {
                    SlaveErrorStats const& stats = snap->slaves[end.slave].stats;
                    errors += stats.rxerr_total[end.port];
                    detail += portName(end) + ": " + std::to_string(stats.lost_total[end.port]) + " lost links, "
                            + std::to_string(stats.rxerr_total[end.port]) + " receive errors\n";
                    if (stats.saturated)
                    {
                        at_least = "+";
                        detail += "S" + std::to_string(slaveLabel(end.slave)) + ": a counter saturated, these are minimums\n";
                    }
                }
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::Selectable(link.name.c_str(), false, ImGuiSelectableFlags_SpanAllColumns);
                ImGui::SetItemTooltip("%s", detail.c_str());
                ImGui::TableNextColumn();
                switch (link.state)
                {
                    case LinkState::up:      { ImGui::TextColored(COLOR_GREEN, "up");    break; }
                    case LinkState::down:    { ImGui::TextColored(COLOR_RED, "no link"); break; }
                    case LinkState::unknown: { ImGui::TextDisabled("?");                 break; }
                }
                for (std::uint64_t count : {link.lost, errors})
                {
                    ImVec4 ink = vec(color::MUTED);
                    if (count > 0)
                    {
                        ink = COLOR_YELLOW;
                    }
                    ImGui::TableNextColumn();
                    ImGui::TextColored(ink, "%llu%s", static_cast<unsigned long long>(count), at_least);
                }
            }
            ImGui::EndTable();
            endCard();
        }

        // Distributed-clock discipline: the master soft-PLL locking the RT cadence to the
        // DC reference, with a live phase-error plot and jitter injection to exercise it on the simulator.
        bool onSimulator() const
        {
            return session_.interfaceName().rfind("tap:", 0) == 0;
        }

        // The injected jitter never outlives the connection it was set on.
        void dropJitter()
        {
            if (dc_master_jitter_us_ != 0)
            {
                dc_master_jitter_us_ = 0;
                session_.setMasterJitter(0);
            }
#ifdef __linux__
            if (dc_sim_jitter_us_ != 0)
            {
                dc_sim_jitter_us_ = 0;
                sim_proc_.setClockJitter(0, 0);
            }
#endif
        }

        void clocksPage()
        {
            auto const snap = session_.snapshot();
            bool const active = snap and snap->dc.active;
            heading("Distributed clocks");
            ImGui::SameLine();
            DcState const state = dcState();
            char const* pll = "Off";
            if (dc_enable_)
            {
                pll = "Not running";
            }
            if (active)
            {
                pll = "PLL acquiring";
                if (snap->dc.locked)
                {
                    pll = "PLL locked";
                }
            }
            pill(pll, state.tone);
            if (active and snap->dc.overran)
            {
                ImGui::SameLine();
                pill("Cycle overrun", Tone::bad);
            }
            note("The master's cycle is phase-locked to the reference clock. Phase error is how far each wake-up lands from its target instant.");

            float const gap = px(14.0f);
            float width = ImGui::GetContentRegionAvail().x;
            if (onSimulator())
            {
                width = (width - gap) / 2.0f;
            }
            referenceCard(width);
            if (onSimulator())
            {
                ImGui::SameLine(0.0f, gap);
                jitterCard(width);
            }

            if (not active)
            {
                char const* why = "Distributed clocks are not disciplining: the cyclic loop is stopped. Set the bus to SAFE-OP or OP to start it.";
                if (not dc_enable_)
                {
                    why = "Distributed clocks are off. Disconnect, then enable them on the connect page.";
                }
                else if (bus_lost_)
                {
                    why = "Distributed clocks are not disciplining: the bus is not responding.";
                }
                info(why);
                dc_phase_history_.clear();
                dc_filt_history_.clear();
                return;
            }
            phaseError(snap->dc);
        }

        // The first slave with distributed clocks, null when there is none.
        Device const* dcReference()
        {
            for (Device const& d : session_.devices())
            {
                if (d.has_dc)
                {
                    return &d;
                }
            }
            return nullptr;
        }

        void referenceCard(float width)
        {
            beginCard("##reference", width);
            row("Reference clock");
            Device const* reference = dcReference();
            if (reference == nullptr)
            {
                ImGui::TextUnformatted("None: no slave has distributed clocks");
            }
            else
            {
                ImGui::Text("S%d %s", slaveLabel(reference->index), reference->name.c_str());
                ImGui::SetItemTooltip("The first slave with distributed clocks");
            }
            row("SYNC0 period");
            if (dc_enable_)
            {
                ImGui::Text("%d ms", cycle_ms_);
                ImGui::SameLine();
                muted("the bus cycle");
            }
            else
            {
                ImGui::TextUnformatted("Off");
            }
            endCard();
        }

        // Tests the PLL: the phase error below should stay locked.
        void jitterCard(float width)
        {
            beginCard("##jitter", width);
            row("Master jitter");
            if (ImGui::SliderInt("##master_jitter", &dc_master_jitter_us_, 0, 200, "%d us"))
            {
                session_.setMasterJitter(static_cast<int64_t>(dc_master_jitter_us_) * 1000);
            }
            ImGui::SetItemTooltip("Delays each cyclic frame sent by KickUI by a random time from 0 to the set value.\n"
                                  "The phase error below should stay locked. Back to 0 at disconnect.");
#ifdef __linux__
            char const* reason = nullptr;
            if (not sim_proc_.running())
            {
                reason = "Needs the simulator started by KickUI";
            }
            row("Sim clock jitter", reason != nullptr);
            beginGreyed(reason);
            if (ImGui::SliderInt("##sim_jitter", &dc_sim_jitter_us_, 0, 200, "%d us"))
            {
                sim_proc_.setClockJitter(0, static_cast<int64_t>(dc_sim_jitter_us_) * 1000);
            }
            endGreyed(reason);
            if (reason == nullptr)
            {
                ImGui::SetItemTooltip("Shifts the reference clock of the simulated slave by a random time from 0 to the set value.\n"
                                      "The phase error below should stay locked. Back to 0 at disconnect.");
            }
#endif
            endCard();
        }

        static std::string phaseText(int64_t ns)
        {
            char text[32];
            if (ns < 1000)
            {
                std::snprintf(text, sizeof(text), "%lld ns", static_cast<long long>(ns));
            }
            else
            {
                std::snprintf(text, sizeof(text), "%.1f us", static_cast<double>(ns) / 1000.0);
            }
            return text;
        }

        void phaseError(DcStats const& dc)
        {
            constexpr double      SAMPLE_PERIOD_S = 0.02;
            constexpr std::size_t MAX_SAMPLES     = 1000;   // 20 s
            constexpr std::size_t MAX_SECONDS     = 20;
            double const t = ImGui::GetTime();
            if (t > dc_next_sample_t_ + 0.5)    // another page was shown: start again
            {
                dc_phase_history_.clear();
                dc_filt_history_.clear();
                dc_maxima_.clear();
                dc_next_sample_t_ = t;
                dc_next_second_t_ = t + 1.0;
                dc_second_max_    = 0;
            }
            // The error farthest from 0 of every cycle since the last sample: the curve misses no spike.
            if (std::llabs(dc.phase_peak_ns) > std::llabs(dc_sample_peak_))
            {
                dc_sample_peak_ = dc.phase_peak_ns;
            }
            while (t >= dc_next_sample_t_)
            {
                dc_next_sample_t_ += SAMPLE_PERIOD_S;
                dc_phase_history_.push_back(static_cast<float>(dc_sample_peak_) / 1000.0f);
                dc_sample_peak_ = 0;
                dc_filt_history_.push_back(static_cast<float>(dc.filtered_error_ns) / 1000.0f);
                for (std::vector<float>* history : {&dc_phase_history_, &dc_filt_history_})
                {
                    if (history->size() > MAX_SAMPLES)
                    {
                        history->erase(history->begin(), history->end() - MAX_SAMPLES);
                    }
                }
            }

            dc_second_max_ = std::max<int64_t>(dc_second_max_, std::llabs(dc.phase_peak_ns));
            if (t >= dc_next_second_t_)
            {
                dc_next_second_t_ = t + 1.0;
                dc_maxima_.push_back(dc_second_max_);
                dc_second_max_ = 0;
                if (dc_maxima_.size() > MAX_SECONDS)
                {
                    dc_maxima_.pop_front();
                }
            }
            if (ImGui::BeginTable("##dc_tiles", 2, ImGuiTableFlags_SizingStretchSame))
            {
                std::string last = "-";
                std::string all  = "-";
                if (not dc_maxima_.empty())
                {
                    last = phaseText(dc_maxima_.back());
                    all  = phaseText(*std::max_element(dc_maxima_.begin(), dc_maxima_.end()));
                }
                ImGui::TableNextColumn();
                tile("Largest error, last second", last.c_str());
                ImGui::TableNextColumn();
                tile("Largest error, last 20 s", all.c_str());
                ImGui::EndTable();
            }

            beginCard("##phase");
            muted("Phase error, us");
            ImGui::SameLine();
            alignRight(ImGui::CalcTextSize("raw").x + ImGui::CalcTextSize("filtered").x + ImGui::CalcTextSize("last 20 s").x + px(56.0f));
            legend("raw", color::ACCENT);
            ImGui::SameLine();
            legend("filtered", color::OK);
            ImGui::SameLine();
            muted("last 20 s");
            chart(px(190.0f), MAX_SAMPLES, {{color::ACCENT, dc_phase_history_}, {color::OK, dc_filt_history_}});
            endCard();
        }

        void devicePage()
        {
            Device* slave = session_.selectedDevice();
            if (slave == nullptr)
            {
                pageHeader("Device", nullptr);
                note("Select a slave in the list.");
                return;
            }

            uint8_t const al = session_.slaveAlStatus(slave->index);
            float const state_width = ImGui::CalcTextSize("INITPRE-OPSAFE-OPOP").x + px(4.0f * 18.0f + 6.0f);

            ImGui::BeginGroup();
            heading(slave->name.c_str());
            ImGui::SameLine();
            if (slave->isMotor())
            {
                pill("DS402", Tone::busy);
                ImGui::SameLine();
            }
            Device const* reference = dcReference();
            if (dc_enable_ and (reference != nullptr) and (reference->index == slave->index))
            {
                pill("DC reference", Tone::idle);
                ImGui::SetItemTooltip("The first slave with distributed clocks: the others follow its time");
                ImGui::SameLine();
            }
            if (not (slave->has_coe or slave->has_foe or slave->has_eoe))
            {
                pill("No mailbox", Tone::idle);
                ImGui::SameLine();
            }
            if (slave->has_coe)
            {
                pill("CoE", Tone::idle);
                ImGui::SameLine();
            }
            if (slave->has_foe)
            {
                pill("FoE", Tone::idle);
                ImGui::SameLine();
            }
            if (slave->has_eoe)
            {
                pill("EoE", Tone::idle);
                ImGui::SameLine();
            }
            if (slave->is_emulated)
            {
                pill("Emulated", Tone::idle);
                ImGui::SetItemTooltip("Device emulation (ESC config 0x141 bit 0): AL status\n"
                                      "mirrors AL control, so the AL error bit only echoes the\n"
                                      "master's ack request. It is filtered from the state display.");
                ImGui::SameLine();
            }
            ImGui::NewLine();
            char ids[128];
            std::snprintf(ids, sizeof(ids), "S%d  @%u  vendor 0x%08X  product 0x%08X",
                          slaveLabel(slave->index), slave->address, slave->vendor_id, slave->product_code);
            muted(ids);
            ImGui::EndGroup();

            ImGui::SameLine();
            if (ImGui::GetContentRegionAvail().x < state_width)
            {
                ImGui::NewLine();   // no room beside the name: the switch takes its own row
            }
            else
            {
                alignRight(state_width);
            }
            ImGui::BeginGroup();
            ImGui::AlignTextToFramePadding();
            muted("ETHERCAT STATE");
            ImGui::SameLine();
            if (bus_lost_)
            {
                pill("unknown", Tone::idle);
            }
            else
            {
                pill(stateLabel(al), esmTone(al, false));
            }
            ImGui::PushID("esm");
            State current = static_cast<State>(al & AL_STATE_MASK);
            if (bus_lost_)
            {
                current = State::INVALID;
            }
            for (auto const& btn : STATE_BUTTONS)
            {
                if (&btn != STATE_BUTTONS.data())
                {
                    ImGui::SameLine(0.0f, px(2.0f));
                }
                char tip[64];
                std::snprintf(tip, sizeof(tip), "Request %s for this slave only", btn.label);
                if (segment(btn.label, btn.state == current, tip, stateLocked()))
                {
                    slave->requestState(static_cast<uint8_t>(btn.state));
                }
            }
            ImGui::PopID();
            ImGui::EndGroup();
            ImGui::Separator();

            if (al & AL_ERROR_BIT)
            {
                beginBox(Tone::bad);
                auto const snap = session_.snapshot();
                uint16_t const code = snap->slaves[slave->index].stats.al_status_code;
                ImGui::Text("AL status 0x%04X, %s: the slave reports an error in %s. Request a state to acknowledge it.",
                            code, ALStatus_to_string(code), stateLabel(al));
                if (smallButton("Acknowledge", Look::plain, nullptr, "Request the state the slave fell back to, with the acknowledge bit"))
                {
                    slave->requestState(al & AL_STATE_MASK);
                }
                endBox();
            }
            std::string state_error = session_.stateActionError(slave->index);
            if (not state_error.empty())
            {
                beginBox(Tone::bad);
                ImGui::TextUnformatted(state_error.c_str());
                endBox();
            }

            // Scope panel widget IDs by slave so per-widget ImGui state (text
            // edits, table scroll) does not bleed across slave selection.
            ImGui::PushID(slave->index);
            if (ImGui::BeginTabBar("##panels"))
            {
                auto tab = [&](Panel& panel)
                {
                    if (panel.appliesTo(*slave) and ImGui::BeginTabItem(panel.title()))
                    {
                        panel.render(session_, *slave);
                        ImGui::EndTabItem();
                    }
                };
                auto& panels = panelsFor(slave->index);
                tab(*panels.front());   // Motor
                if (ImGui::BeginTabItem("Overview"))
                {
                    overview(*slave);
                    ImGui::EndTabItem();
                }
                for (std::size_t i = 1; i < panels.size(); ++i)
                {
                    tab(*panels[i]);
                }
                ImGui::EndTabBar();
            }
            ImGui::PopID();
        }

        void overview(Device& slave)
        {
            float const gap   = px(14.0f);
            float const total = ImGui::GetContentRegionAvail().x;
            float left  = total;
            float right = total;
            bool const side_by_side = total >= px(700.0f);
            if (side_by_side)
            {
                left  = (total - gap) * 0.55f;
                right = total - gap - left;
            }
            auto value = [](char const* label, std::string const& text)
            {
                row(label);
                ImGui::TextUnformatted(text.c_str());
            };
            auto hex = [](uint32_t number)
            {
                char text[16];
                std::snprintf(text, sizeof(text), "0x%08X", number);
                return std::string(text);
            };

            beginCard("##identity", left);
            muted("Identity");
            value("Name", slave.name);
            value("Vendor", hex(slave.vendor_id));
            value("Product", hex(slave.product_code));
            value("Station address", std::to_string(slave.address));
            std::string mailbox;
            for (auto const& [present, name] : {std::pair{slave.has_coe, "CoE"}, std::pair{slave.has_foe, "FoE"}, std::pair{slave.has_eoe, "EoE"}})
            {
                if (present)
                {
                    if (not mailbox.empty())
                    {
                        mailbox += ", ";
                    }
                    mailbox += name;
                }
            }
            if (mailbox.empty())
            {
                mailbox = "None";
            }
            value("Mailbox", mailbox);
            char const* clocks = "No";
            if (slave.has_dc)
            {
                clocks = "Yes";
            }
            value("DC support", clocks);
            profileRows(slave);
            endCard();

            if (side_by_side)
            {
                ImGui::SameLine(0.0f, gap);
            }
            beginCard("##ports", right);
            muted("Ports");
            auto const snap = session_.snapshot();
            if (snap and (slave.index < static_cast<int>(snap->slaves.size())))
            {
                SlaveSnapshot const& s = snap->slaves[slave.index];
                auto const& nodes = snap->topology.nodes;   // aligned with the slaves
                for (int port = 0; port < 4; ++port)
                {
                    row(("Port " + std::to_string(port)).c_str());
                    if ((slave.index >= static_cast<int>(nodes.size())) or (not nodes[slave.index].answers))
                    {
                        ImGui::TextDisabled("unknown");
                    }
                    else if (s.port_com[port])
                    {
                        ImGui::TextColored(COLOR_GREEN, "up");
                    }
                    else if (nodes[slave.index].port_loop[port])
                    {
                        ImGui::TextDisabled("loop");
                        ImGui::SetItemTooltip("Closed: frames turn around here");
                    }
                    else
                    {
                        ImGui::TextDisabled("not linked");
                    }
                    ImVec4 ink = vec(color::MUTED);
                    if ((s.stats.lost_total[port] > 0) or (s.stats.rxerr_total[port] > 0))
                    {
                        ink = COLOR_YELLOW;
                    }
                    char counters[64];
                    std::snprintf(counters, sizeof(counters), "lost %llu, rx err %llu", static_cast<unsigned long long>(s.stats.lost_total[port]),
                                  static_cast<unsigned long long>(s.stats.rxerr_total[port]));
                    ImGui::SameLine();
                    alignRight(ImGui::CalcTextSize(counters).x);
                    ImGui::TextColored(ink, "%s", counters);
                }
            }
            endCard();
        }

        void profileRows(Device& slave)
        {
            ProfileInfo const& detected = profileInfo(slave.detected_profile);
            row("Profile");
            if (not slave.has_coe)
            {
                ImGui::TextUnformatted("None (no CoE mailbox)");
                return;
            }
            ImGui::Text("%s, detected from 0x1000", detected.name);
            // Slot 0 is "Auto" (follow detection), then one entry per selectable profile.
            auto const& profiles = selectableProfiles();
            std::vector<char const*> labels{"Auto (follow detection)"};
            int current_profile = 0;
            for (size_t i = 0; i < profiles.size(); ++i)
            {
                labels.push_back(profiles[i].name);
                if (profiles[i].profile == slave.forced_profile)
                {
                    current_profile = static_cast<int>(i + 1);
                }
            }
            row("Override");
            ImGui::SetNextItemWidth(px(220.0f));
            char const* locked = nullptr;
            if (session_.isOperatingAny() or bus_pending_)
            {
                locked = "Set the bus to PRE-OP first: the running mapping uses this profile";
            }
            beginGreyed(locked);
            bool const changed = ImGui::Combo("##profile", &current_profile, labels.data(), static_cast<int>(labels.size()));
            endGreyed(locked);
            if (changed)
            {
                if (current_profile == 0)
                {
                    slave.forceProfile(Profile::Unknown);
                }
                else
                {
                    slave.forceProfile(profiles[current_profile - 1].profile);
                }
                // An included slave carries the config of its old profile: include it again.
                if (slave.isConfigured())
                {
                    slave.unconfigureSlave();
                    if (slave.isMotor())
                    {
                        slave.configureSlave(defaultMotorConfig());
                    }
                    else
                    {
                        slave.includeSlave();
                    }
                }
            }
        }

        void logPage()
        {
            pageHeader("Log", "Bus events and fallbacks, newest first; the last 500 are kept. The status bar counts the unread warnings and errors.");
            std::array<Choice<Severity>, 3> const filters{{
                {Severity::info,    "All"},
                {Severity::warning, "Warnings", "Warnings and errors"},
                {Severity::error,   "Errors"},
            }};
            segmented<Severity>("##log_filter", filters, log_filter_);
            ImGui::SameLine();
            char const* ack_reason = nullptr;
            if (event_log_.unreadAlerts() == 0)
            {
                ack_reason = "Nothing unread";
            }
            if (smallButton("Mark all read", Look::plain, ack_reason, "Clear the count of the status bar. The history stays."))
            {
                event_log_.ackAll();
            }
            ImGui::SameLine();
            auto const& entries = event_log_.entries();
            char const* empty_reason = nullptr;
            if (entries.empty())
            {
                empty_reason = "The log is empty";
            }
            if (smallButton("Copy", Look::plain, empty_reason, "Copy the whole log to the clipboard"))
            {
                std::string all;
                for (auto const& e : entries)
                {
                    all += e.when + "  " + e.text + "\n";
                }
                ImGui::SetClipboardText(all.c_str());
            }
            ImGui::SameLine();
            if (smallButton("Clear", Look::plain, empty_reason))
            {
                event_log_.clear();
            }
            ImGui::SameLine();
            char count[32];
            std::snprintf(count, sizeof(count), "%zu entries", entries.size());
            ImGui::AlignTextToFramePadding();
            muted(count);

            size_t const first_unread = entries.size() - event_log_.unread();
            int shown = 0;
            if (ImGui::BeginTable("##log", 3, ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersOuter | ImGuiTableFlags_BordersInnerH))
            {
                ImGui::TableSetupScrollFreeze(0, 1);
                ImGui::TableSetupColumn("Time", ImGuiTableColumnFlags_WidthFixed, px(74.0f));
                ImGui::TableSetupColumn("Level", ImGuiTableColumnFlags_WidthFixed, px(90.0f));
                ImGui::TableSetupColumn("Message", ImGuiTableColumnFlags_WidthStretch);
                ImGui::TableHeadersRow();
                for (size_t n = entries.size(); n > 0; --n)   // newest first
                {
                    size_t const i = n - 1;
                    auto const& e = entries[i];
                    if (e.severity < log_filter_)
                    {
                        continue;
                    }
                    ++shown;
                    ImGui::TableNextRow();
                    if ((i >= first_unread) and (e.severity != Severity::info))
                    {
                        ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, color::PANEL2);
                    }
                    ImGui::TableNextColumn();
                    muted(e.when.c_str());
                    ImGui::TableNextColumn();
                    Tone tone = Tone::idle;
                    char const* level = "info";
                    if (e.severity == Severity::warning)
                    {
                        tone  = Tone::warn;
                        level = "warning";
                    }
                    if (e.severity == Severity::error)
                    {
                        tone  = Tone::bad;
                        level = "error";
                    }
                    dot(tone);
                    ImGui::SameLine();
                    ImGui::TextColored(vec(toneColor(tone)), "%s", level);
                    ImGui::TableNextColumn();
                    ImGui::TextWrapped("%s", e.text.c_str());
                }
                if (shown == 0)
                {
                    char const* why = "No events yet.";
                    if (not entries.empty())
                    {
                        why = "Nothing at this level. Switch to All to see the other events.";
                    }
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(2);
                    note(why);
                }
                ImGui::EndTable();
            }
        }

        // The label to show for a discovered slave at scan index `i`: its editor S#
        // when we can map it, else the scan index itself.
        int slaveLabel(int scan_index) const
        {
            if (use_editor_labels_ and (scan_index >= 0)
                and (scan_index < static_cast<int>(scan_to_editor_.size())))
            {
                return scan_to_editor_[scan_index];
            }
            return scan_index;
        }

        void renderPrivilegeDialog()
        {
            priv_.reap();
            if (session_.needsPrivilege() and not session_.isConnecting())
            {
                show_privilege_dialog_ = true;
                session_.clearNeedsPrivilege();
            }
            if (show_privilege_dialog_)
            {
                ImGui::OpenPopup("Privilege Required");
                show_privilege_dialog_ = false;
            }

            ImVec2 center = ImGui::GetMainViewport()->GetCenter();
            ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
            ImGui::SetNextWindowSize(ImVec2(px(520.0f), 0.0f), ImGuiCond_Always);

            if (not ImGui::BeginPopupModal("Privilege Required"))
            {
                return;
            }

            ImGui::TextWrapped(
                "Raw Ethernet access requires the CAP_NET_RAW capability.\n\n"
                "Click \"Grant\" to set the capability on this executable "
                "(the system will prompt for your password).");
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

#ifdef __linux__
            priv_.ensureCommand();
            bool have_path = not priv_.exePath().empty();

            if (priv_.granted())
            {
                ImGui::TextColored(COLOR_GREEN, "Capability granted. Restart to apply.");
                ImGui::Spacing();
                if (have_path)
                {
                    if (ImGui::Button("Restart Now", ImVec2(px(160.0f), 0.0f)))
                    {
                        // execv skips destructors: stop the bus and the child sim
                        // first, else the sim is orphaned holding its tap shm.
                        session_.disconnect();
                        stopSimulator();
                        std::vector<char> exe(priv_.exePath().begin(), priv_.exePath().end());
                        exe.push_back('\0');
                        char* args[] = {exe.data(), nullptr};
                        execv(exe.data(), args);
                        priv_.setError("Restart failed. Please close and reopen KickUI.");
                        priv_.resetGranted();
                    }
                }
                else
                {
                    ImGui::TextDisabled("Restart KickUI manually to apply.");
                }
            }
            else
            {
                if (priv_.running())
                {
                    ImGui::TextColored(COLOR_YELLOW, "Granting (answer the password prompt)...");
                }
                ImGui::BeginDisabled(priv_.command().empty() or priv_.running());
                if (ImGui::Button("Grant Capability", ImVec2(px(160.0f), 0.0f)))
                {
                    priv_.grant();
                }
                ImGui::EndDisabled();

                if (priv_.command().empty() and have_path)
                {
                    ImGui::TextWrapped("No pkexec/kdesu found. Run manually:\n"
                        "  sudo /usr/sbin/setcap cap_net_raw,cap_net_admin+ep %s", priv_.exePath().c_str());
                }
                if (not priv_.error().empty())
                {
                    ImGui::TextColored(COLOR_YELLOW, "%s", priv_.error().c_str());
                }
            }
#else
            ImGui::TextDisabled("Automatic privilege escalation is only available on Linux.");
#endif

            ImGui::SameLine();
            ImGui::BeginDisabled(priv_.running());
            if (ImGui::Button("Cancel", ImVec2(px(120.0f), 0.0f)))
            {
                priv_.resetGranted();
                priv_.clearError();
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndDisabled();

            ImGui::EndPopup();
        }

        // The set of feature panels for one device. Built per device so each
        // device gets its OWN panel instances -- no widget state bleeds across
        // slaves. Adding a feature (ESM, error counters, EoE/FoE/SoE, ...) = one
        // push_back here + a Panel subclass that appliesTo the right capability.
        static std::vector<std::unique_ptr<Panel>> makePanels()
        {
            std::vector<std::unique_ptr<Panel>> panels;
            panels.push_back(std::make_unique<MotorPanel>());
            panels.push_back(std::make_unique<SdoPanel>());
            panels.push_back(std::make_unique<ProcessDataPanel>());
            panels.push_back(std::make_unique<FoePanel>());
            return panels;
        }

        std::vector<std::unique_ptr<Panel>>& panelsFor(int device_index)
        {
            auto it = device_panels_.find(device_index);
            if (it == device_panels_.end())
            {
                it = device_panels_.emplace(device_index, makePanels()).first;
            }
            return it->second;
        }

        BusSession session_;
        Page       page_ = Page::bus;

        static constexpr char const* SET_AT_CONNECT = "Set at connect. Disconnect to change it.";
        static constexpr double BUS_STATE_TIMEOUT_S = 15.0;
        State       bus_state_        = State::PRE_OP;  // last state asked for the whole bus
        bool        bus_pending_      = false;
        bool        bus_disable_sent_ = false;
        bool        bus_final_sent_   = false;
        bool        bus_stop_sent_    = false;
        bool        bus_preop_sent_   = false;
        bool        bus_mapping_sent_ = false;
        double      bus_deadline_     = 0.0;
        std::string bus_error_;
        bool        auto_included_    = false;
        bool        was_operating_    = false;
        Severity   log_filter_ = Severity::info;
        std::unordered_map<int, std::vector<std::unique_ptr<Panel>>> device_panels_;
        int  iface_index_ = 0;
        std::string redundant_iface_;
        bool dc_enable_   = false;  // DC sync is opt-in
        int  cycle_ms_    = 1;
        bool detect_was_running_ = false;   // edge: auto-select once when a probe ends

        bool            show_privilege_dialog_ = false;
        PrivilegeHelper priv_;

        // The simulator: editor scene (all platforms) + child process (Linux).
        SimScene    scene_;
        SimGraph    sim_graph_;
        bool        scene_dirty_ = false;
        std::string sim_error_;
        // Default scene path (relative). Set $KICKCAT_SIM_SCENE to point "Launch
        // Simulator" at another scene file without a rebuild, or pick one via
        // Browse. Load is one-time in Shell().
        char        sim_scene_path_[256] = "sim_scene.txt";  // save/load the editor scene
        std::string sim_scene_msg_;
        bool        sim_scene_ok_ = true;   // last save/load outcome (colors the message)
#ifdef __linux__
        SimulatorProcess sim_proc_;
        sim::SimStats      sim_last_stats_{};       // most recent window drained
        bool               sim_has_stats_ = false;
        std::vector<float> sim_avg_history_;        // per-window avg (µs), for the sparkline
#endif

        // DC / soft-PLL panel state (UI thread only). Displayed values are downsampled
        // off the RT loop so they are readable; histories feed the overlaid plot.
        std::vector<float> dc_phase_history_;      // recent raw phase error (µs)
        std::vector<float> dc_filt_history_;       // recent filtered (EMA) error (µs)
        double             dc_next_sample_t_ = 0.0;  // next ImGui::GetTime() to sample the curve at
        std::deque<int64_t> dc_maxima_;              // largest |phase error| of each past second (ns)
        double             dc_next_second_t_ = 0.0;
        int64_t            dc_sample_peak_   = 0;    // of the point being sampled
        int64_t            dc_second_max_    = 0;    // of the current second
        int                dc_master_jitter_us_ = 0;  // injected master-side jitter slider
        int                dc_sim_jitter_us_    = 0;  // injected simulator ref-clock jitter slider

        EventLog     event_log_;
        TopologyView topo_view_;
        bool         bus_lost_ = false;  // nobody answers: slaves stale, render greyed
        bool         sim_gone_ = false;

        // Coherent slave labels: the master discovers slaves in EtherCAT scan
        // (processing) order, which differs from the editor's add order. When we
        // launched the sim from the editor we map each scan position back to its
        // editor S# so every view (slave list, device, topology) shows the SAME
        // label for a given slave. Empty / disabled => fall back to the scan index.
        std::vector<int> scan_to_editor_;
        bool             use_editor_labels_ = false;
    };
}

int main(int, char**)
{
    kickcat::gui::GuiApp gui{"KickUI"};
    if (not gui.valid())
    {
        return 1;
    }
    kickcat::kickui::g_mono_font = gui.monoFont();
    kickcat::kickui::g_ui_scale  = gui.scale();
    kickcat::kickui::applyTheme();
    gui.setClearColor(kickcat::kickui::vec(kickcat::kickui::color::BACKGROUND));
    gui.setHostWindowPadding(ImVec2(0.0f, 0.0f));

    kickcat::kickui::Shell shell;
    gui.run([&shell]{ shell.render(); });

    return 0;
}
