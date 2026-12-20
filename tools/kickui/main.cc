#include <cfloat>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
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

#include "GuiApp.h"

#include "BusProtocol.h"
#include "BusSession.h"
#include "EtherCATPanel.h"
#include "EventLog.h"
#include "FoePanel.h"
#include "MotorPanel.h"
#include "Panel.h"
#include "PdoValuesPanel.h"
#include "PrivilegeHelper.h"
#include "SdoPanel.h"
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
            int const count = slaveCount();
            char const* plural = "s";
            if (count == 1)
            {
                plural = "";
            }
            return std::to_string(count) + " slave" + plural;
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
                    session_.disconnect();
                }
                ImGui::SameLine();
                verticalSeparator();
                ImGui::SameLine();
                operationControls();
            }
            ImGui::EndChild();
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
                tone  = Tone::ok;
                name  = session_.interfaceName();
                where = slaveCountText();
                state = "Connected";
                tip   = "Open the bus topology";
                if (session_.isOperatingAny())
                {
                    state = "Operating";
                }
                if (bus_lost_)
                {
                    tone  = Tone::warn;
                    state = "Bus not responding";
                }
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

        // Bus-level operation: the PDO mapping is built ONCE (at PRE-OP) over every
        // slave marked "Include in mapping", then the cyclic loop runs continuously.
        // To change the mapped set, drop back to PRE-OP and re-apply.
        void operationControls()
        {
            if (session_.isOperatingAny())
            {
                ImGui::AlignTextToFramePadding();
                dot(Tone::ok);
                ImGui::SameLine();
                ImGui::TextUnformatted("Operating, mapping applied");
                ImGui::SameLine();
                if (button("Back to PRE-OP (all)", Look::plain, nullptr,
                           "Stop the cyclic loop and return the whole bus to PRE-OP\n"
                           "so the mapped set can be changed and re-applied."))
                {
                    session_.backToPreOp();
                }
                return;
            }

            // Map every mappable slave (DS402 drives get their motor config,
            // generic slaves a plain include), map, and run -- in one click.
            if (button("All slaves to OP", Look::go, nullptr,
                       "Include every mappable slave, map them, and drive the\n"
                       "whole bus to OPERATIONAL in one step.\n"
                       "Generic slaves reach OP; DS402 drives stop at SAFE-OP."))
            {
                for (auto& d : session_.devices())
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
                session_.applyMapping();
            }
            ImGui::SameLine();
            if (button("Apply mapping", Look::plain, nullptr,
                       "Map only the slaves you ticked and start the cyclic loop.\n"
                       "Generic slaves go to OP; DS402 drives stop at SAFE-OP."))
            {
                session_.applyMapping();
            }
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
            if (event_log_.unacked() > 0)
            {
                log_badge = Tone::warn;
                if (event_log_.unackedSevere())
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
                session_.rescan();
            }
            if (session_.isConnected())
            {
                renderSlaveList();
            }
            else
            {
                note("No bus yet. Pick an interface and connect.");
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
            if (showingConnect())
            {
                connectPage();
                return;
            }
            switch (page_)
            {
                case Page::bus:
                {
                    pageHeader("Bus topology", "What the master sees from each slave's port links.");
                    TopologyView::SimHooks hooks;
#ifdef __linux__
                    hooks.running         = sim_proc_.running();
                    hooks.broken_links    = &sim_proc_.brokenLinks();
                    hooks.set_link_broken = [this](int a, int b, bool broken)
                    {
                        sim_proc_.setLinkBroken(a, b, broken);
                    };
#endif
                    topo_view_.render(session_, scene_,
                                      [this](int i) { return slaveLabel(i); }, bus_lost_, hooks);
                    break;
                }
                case Page::device:
                {
                    renderDeviceDetail();
                    break;
                }
                case Page::clocks:
                {
                    pageHeader("Distributed clocks", nullptr);
                    renderDcPanel();
                    break;
                }
                case Page::log:
                {
                    pageHeader("Log", "Bus events since connect, and the error counters of each slave.");
                    renderDiagnostics(session_.snapshot());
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

        // Connection state and unacknowledged bus events (red if any unacked event is severe).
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
                tone  = Tone::ok;
                state = session_.interfaceName() + "  " + slaveCountText();
                if (bus_lost_)
                {
                    tone = Tone::warn;
                    state += ", bus not responding";
                }
            }
            dot(tone);
            ImGui::SameLine();
            ImGui::TextUnformatted(state.c_str());

            size_t const unacked = event_log_.unacked();
            if (unacked > 0)
            {
                Tone events_tone = Tone::warn;
                if (event_log_.unackedSevere())
                {
                    events_tone = Tone::bad;
                }
                char const* plural = "s";
                if (unacked == 1)
                {
                    plural = "";
                }
                char events[48];
                std::snprintf(events, sizeof(events), "%zu bus event%s", unacked, plural);
                ImGui::SameLine(0.0f, px(24.0f));
                if (pill(events, events_tone, true))
                {
                    page_ = Page::log;
                }
                ImGui::SetItemTooltip("Open the Log");
                ImGui::SameLine();
                if (smallButton("Ack", Look::plain, nullptr, "Acknowledge all (details in the Log)"))
                {
                    event_log_.ackAll();
                }
                ImGui::SameLine();
                muted(event_log_.entries().back().text.c_str());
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
            ImGui::TextUnformatted("KickUI");
            ImGui::EndMenuBar();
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
        void renderSimStats()
        {
            if (not sim_has_stats_)
            {
                ImGui::TextDisabled("frame timing: waiting for first window...");
                return;
            }

            double const min_us = sim_last_stats_.min_ns / 1000.0;
            double const max_us = sim_last_stats_.max_ns / 1000.0;
            double const avg_us = sim_last_stats_.avg_ns / 1000.0;
            ImGui::Text("frame timing (n=%llu)", static_cast<unsigned long long>(sim_last_stats_.window));
            ImGui::Text("  min %.1f  max %.1f  avg %.1f \xc2\xb5s  (jitter \xc2\xb1%.1f)",
                        min_us, max_us, avg_us, (max_us - min_us) / 2.0);

            if (not sim_avg_history_.empty())
            {
                char overlay[32];
                std::snprintf(overlay, sizeof(overlay), "avg %.0f \xc2\xb5s", avg_us);
                ImGui::PlotLines("##sim_avg", sim_avg_history_.data(),
                                 static_cast<int>(sim_avg_history_.size()),
                                 0, overlay, FLT_MAX, FLT_MAX, ImVec2(px(220.0f), px(40.0f)));
            }
        }

        void renderSimulator()
        {
            pageHeader("Simulator", "An emulated bus with no hardware: launch it, then connect through the tap:client interface.");

            bool running = sim_proc_.running();
            // Frozen only while the sim is running (you can't reconfigure a live
            // sim). Once stopped, the config is editable again even if a stale
            // session is still up -- launchSimulator() refuses while connected.
            ImGui::BeginDisabled(running);

            // One row per simulated slave: config + its parent. Just pick a parent;
            // the downstream port on that parent is assigned automatically, so
            // branches never collide. The assigned port is shown read-only. S0 is
            // the root, wired to the master.
            ImGui::TextDisabled("Pick each slave's parent; branch ports are auto-assigned.");
            std::vector<int> ports = scene_.assignedPorts();
            for (int i = 0; i < static_cast<int>(scene_.slaves.size()); ++i)
            {
                ImGui::PushID(i);
                SimSlave& s = scene_.slaves[i];
                ImGui::AlignTextToFramePadding();
                ImGui::Text("S%d", i);
                ImGui::SameLine();
                ImGui::SetNextItemWidth(px(150.0f));
                ImGui::InputText("##cfg", s.config, sizeof(s.config));
                ImGui::SameLine();
                if (ImGui::Button("..."))
                {
                    auto sel = pfd::open_file("Select slave config", dialogStartDir(s.config),
                                              {"Slave config", "*.json", "All files", "*"}).result();
                    if (not sel.empty())
                    {
                        std::string chosen = relativeToCwd(sel[0]);
                        std::snprintf(s.config, sizeof(s.config), "%s", chosen.c_str());
                    }
                }

                ImGui::SameLine();
                ImGui::SetNextItemWidth(px(80.0f));
                std::string parent_label = "master";
                if (s.parent >= 0) { parent_label = "S" + std::to_string(s.parent); }
                if (ImGui::BeginCombo("##parent", parent_label.c_str()))
                {
                    if (ImGui::Selectable("master", s.parent == -1)) { s.parent = -1; }
                    for (int p = 0; p < i; ++p)   // only earlier slaves: keeps the tree acyclic
                    {
                        std::string lbl = "S" + std::to_string(p);
                        if (ImGui::Selectable(lbl.c_str(), s.parent == p)) { s.parent = p; }
                    }
                    ImGui::EndCombo();
                }
                if (s.parent >= 0)
                {
                    ImGui::SameLine();
                    if (ports[i] >= 0)
                    {
                        ImGui::TextDisabled("\xe2\x86\x92 S%d port %d", s.parent, ports[i]);
                    }
                    else
                    {
                        ImGui::TextColored(COLOR_RED, "\xe2\x86\x92 S%d (no free port!)", s.parent);
                    }
                }
                ImGui::PopID();
            }

            if (ImGui::Button("Add slave"))
            {
                SimSlave s;
                s.parent = static_cast<int>(scene_.slaves.size()) - 1;  // default: chain off the tail
                scene_.slaves.push_back(s);
            }
            ImGui::SameLine();
            ImGui::BeginDisabled(scene_.slaves.size() <= 1);
            if (ImGui::Button("Remove slave"))
            {
                scene_.slaves.pop_back();
                for (SimSlave& s : scene_.slaves)
                {
                    if (s.parent >= static_cast<int>(scene_.slaves.size())) { s.parent = -1; }
                }
            }
            ImGui::EndDisabled();

            ImGui::Checkbox("Cable redundancy (ring)", &scene_.redundancy);
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("Close the ring on the tail slave and run a redundant tap pair.\n"
                                  "Connect via tap:client to use the redundant path too.");
            }

            ImGui::EndDisabled();

            // Save/load the editor scene. Save is read-only, so it stays enabled
            // while the sim runs (snapshot the live config); Load would desync the
            // editor from the running sim, so it is gated like the rest.
            // The text field holds the path; "Browse..." fills it via a dialog,
            // and Save/Load act on whatever it holds.
            bool const load_gated = (running or session_.isConnected() or session_.isConnecting());
            ImGui::SetNextItemWidth(px(170.0f));
            ImGui::InputText("scene", sim_scene_path_, sizeof(sim_scene_path_));
            ImGui::SameLine();
            if (ImGui::Button("...##scene"))
            {
                auto sel = pfd::open_file("Select simulator scene", dialogStartDir(sim_scene_path_),
                                          {"Scene files", "*.txt", "All files", "*"}).result();
                if (not sel.empty())
                {
                    std::string chosen = relativeToCwd(sel[0]);
                    std::snprintf(sim_scene_path_, sizeof(sim_scene_path_), "%s", chosen.c_str());
                    // Picking a scene means you want it loaded -- do it now (unless a live
                    // sim/session would desync). The Load button stays for a typed/edited path.
                    if (not load_gated) { sim_scene_ok_ = scene_.load(sim_scene_path_, sim_scene_msg_); }
                }
            }
            ImGui::SameLine();
            if (ImGui::Button("Save")) { sim_scene_ok_ = scene_.save(sim_scene_path_, sim_scene_msg_); }
            ImGui::SameLine();
            ImGui::BeginDisabled(load_gated);
            if (ImGui::Button("Load")) { sim_scene_ok_ = scene_.load(sim_scene_path_, sim_scene_msg_); }
            ImGui::EndDisabled();
            if (load_gated and ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            {
                ImGui::SetTooltip("Load is disabled while a simulator is running or a bus is\n"
                                  "connected (it would desync the editor). Stop/disconnect first.");
            }
            if (not sim_scene_msg_.empty())
            {
                ImVec4 col = COLOR_GREEN;
                if (not sim_scene_ok_) { col = COLOR_RED; }
                ImGui::TextColored(col, "%s", sim_scene_msg_.c_str());
            }

            if (running)
            {
                ImGui::TextColored(COLOR_GREEN, "\xe2\x97\x8f simulator running (pid %d)", sim_proc_.pid());
                renderSimStats();
                if (ImGui::Button("Stop simulator")) { stopSimulator(); }
            }
            else
            {
                if (ImGui::Button("Launch simulator")) { launchSimulator(); }
            }
            if (not sim_error_.empty())
            {
                ImGui::TextColored(COLOR_YELLOW, "%s", sim_error_.c_str());
            }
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
                bus_lost_ = true;
            }
        }

        ImVec4 slaveStateColor(int slave_index)
        {
            return esmColor(session_.slaveAlStatus(slave_index), bus_lost_);
        }

        void connectPage()
        {
            pageHeader("Connect to a bus", "Pick the network interface of the EtherCAT bus. Detect probes each interface for an EtherCAT network.");

            // The simulator pseudo-interface "tap:client" shows its friendly
            // description instead of the raw connection string. Probed interfaces
            // carry their detection outcome.
            auto ifaceLabel = [this](NetworkInterface const& nif) -> std::string
            {
                std::string label;
                if (nif.name == "tap:client")
                {
                    label = nif.description;
                }
                else
                {
                    label = nif.name + "  (" + nif.description + ")";
                }
                int found = session_.detectResult(nif.name);
                if (found > 0)
                {
                    char const* plural = "s";
                    if (found == 1)
                    {
                        plural = "";
                    }
                    label += ", EtherCAT: " + std::to_string(found) + " slave" + plural;
                }
                else if (found == 0)
                {
                    label += ", no EtherCAT";
                }
                return label;
            };

            auto const& ifaces = session_.interfaces();
            bool const has_iface = (iface_index_ >= 0) and (iface_index_ < static_cast<int>(ifaces.size()));
            std::string preview = "(no interface)";
            if (has_iface)
            {
                preview = ifaceLabel(ifaces[iface_index_]);
            }

            ImGui::Spacing();
            row("Interface");
            if (ImGui::BeginCombo("##iface", preview.c_str()))
            {
                for (int i = 0; i < static_cast<int>(ifaces.size()); ++i)
                {
                    bool selected = (i == iface_index_);
                    if (ImGui::Selectable(ifaceLabel(ifaces[i]).c_str(), selected))
                    {
                        iface_index_ = i;
                    }
                    if (selected)
                    {
                        ImGui::SetItemDefaultFocus();
                    }
                }
                ImGui::EndCombo();
            }

            ImGui::BeginDisabled(session_.isConnecting());
            row("Bus cycle (ms)");
            ImGui::SetNextItemWidth(px(120.0f));
            ImGui::InputInt("##cycle", &cycle_ms_);
            if (cycle_ms_ < 1)
            {
                cycle_ms_ = 1;
            }
            row("Distributed clocks");
            ImGui::Checkbox("Sync slaves on SYNC0", &dc_enable_);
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
                probe_reason = "Detecting";
            }

            ImGui::Spacing();
            if (button("Connect", Look::primary, connect_reason))
            {
                session_.setDcConfig(dc_enable_, cycle_ms_);
                // A redundant simulator (ring) exposes its second port on the
                // default tap_redundant pair: connect the master to it too.
                std::string redundant = "";
                if (scene_.redundancy and (ifaces[iface_index_].name == "tap:client"))
                {
                    redundant = "tap:client";
                }
                session_.setRedundancy(redundant);
                session_.connect(ifaces[iface_index_].name);
            }
            ImGui::SameLine();
            char const* refresh_reason = nullptr;
            if (session_.isConnecting())
            {
                refresh_reason = "Connecting";
            }
            if (button("Refresh", Look::plain, refresh_reason, "List the network interfaces again"))
            {
                session_.refreshInterfaces();
            }
            ImGui::SameLine();
            if (button("Detect", Look::plain, probe_reason,
                       "Probe each interface for an EtherCAT network\n"
                       "(broadcast read; the answer count is the number of slaves)"))
            {
                session_.detectNetworks();
                detect_was_running_ = true;
            }

            if (session_.isDetecting())
            {
                ImGui::SameLine();
                ImGui::AlignTextToFramePadding();
                muted("Detecting...");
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

            // Fixed columns keep the state pills aligned across rows. The leading
            // checkbox is "include in the PDO mapping" (disabled once the loop is running).
            bool operating = session_.isOperatingAny();
            if (not ImGui::BeginTable("##slaves", 3, ImGuiTableFlags_SizingFixedFit))
            {
                return;
            }
            ImGui::TableSetupColumn("##map",   ImGuiTableColumnFlags_WidthFixed, px(22.0f));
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
                if (slave.has_coe or slave.sii_pdo)
                {
                    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + (height - ImGui::GetFrameHeight()) / 2.0f);
                    bool mapped = slave.isConfigured();
                    ImGui::BeginDisabled(operating);
                    if (ImGui::Checkbox("##map", &mapped))
                    {
                        if (not mapped)              { slave.unconfigureSlave(); }
                        else if (slave.isMotor())    { slave.configureSlave(defaultMotorConfig()); }
                        else                         { slave.includeSlave(); }
                    }
                    ImGui::EndDisabled();
                    ImGui::SetItemTooltip("Include in the PDO mapping");
                }

                ImGui::TableSetColumnIndex(1);
                ImVec2 const at = ImGui::GetCursorScreenPos();
                if (ImGui::Selectable("##row", i == session_.selected(), ImGuiSelectableFlags_None, ImVec2(0.0f, height - px(2.0f))))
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
                char label[128];
                std::snprintf(label, sizeof(label), "S%d  %s", slaveLabel(i), slave.name.c_str());
                ImDrawList* drawing = ImGui::GetWindowDrawList();
                float const text_x = at.x + px(4.0f);
                float const top    = at.y + px(2.0f);
                ImVec4 const clip(at.x, at.y, at.x + ImGui::GetContentRegionAvail().x, at.y + height);
                drawing->AddText(nullptr, 0.0f, ImVec2(text_x, top), color::INK, label, nullptr, 0.0f, &clip);
                drawing->AddText(nullptr, 0.0f, ImVec2(text_x, top + line), color::MUTED, kind.c_str(), nullptr, 0.0f, &clip);

                ImGui::TableSetColumnIndex(2);
                ImGui::SetCursorPosY(ImGui::GetCursorPosY() + (height - line - px(2.0f)) / 2.0f);
                uint8_t al = session_.slaveAlStatus(i);
                pill(stateLabel(al), esmTone(al, bus_lost_));

                ImGui::PopID();
            }
            ImGui::EndTable();
        }

        // Distributed-clock discipline: shows the master soft-PLL locking the RT
        // cadence to the DC reference, with a live phase-error plot, plus jitter
        // injection knobs (master-side and simulator reference clock) to exercise it.
        void renderDcPanel()
        {
            auto snap = session_.snapshot();
            if ((not snap) or (not snap->dc.active))
            {
                ImGui::TextDisabled("Distributed clocks are not disciplining.");
                ImGui::TextWrapped("Enable DC before connecting and operate the bus: the master "
                                   "phase-locks its cycle to the reference clock (soft PLL).");
                dc_phase_history_.clear();
                dc_filt_history_.clear();
                return;
            }

            DcStats const& dc = snap->dc;

            if (dc.locked) { ImGui::TextColored(COLOR_GREEN, "\xe2\x97\x8f PLL LOCKED"); }
            else           { ImGui::TextColored(COLOR_YELLOW, "\xe2\x97\x8f PLL acquiring..."); }
            if (dc.overran)
            {
                ImGui::SameLine();
                ImGui::TextColored(COLOR_RED, "  cycle overrun");
            }

            ImGui::TextWrapped("The master's cycle is phase-locked to the DC reference clock. "
                               "Phase error is how far each wake-up lands from the target instant; "
                               "the PLL drives it to zero and reports LOCKED once it stays small.");

            // The RT loop updates far faster than we render, so downsample to a fixed cadence:
            // the numbers and the plot advance ~10x/s, slow enough to read and stable to compare.
            constexpr size_t MAX_SAMPLES = 480;   // ~48 s of history at 10 Hz
            double const t = ImGui::GetTime();
            if (t >= dc_next_sample_t_)
            {
                dc_next_sample_t_ = t + 0.1;   // 10 Hz
                dc_disp_phase_ns_ = dc.phase_error_ns;
                dc_disp_filt_ns_  = dc.filtered_error_ns;
                dc_phase_history_.push_back(static_cast<float>(dc.phase_error_ns) / 1000.0f);
                dc_filt_history_.push_back(static_cast<float>(dc.filtered_error_ns) / 1000.0f);
                if (dc_phase_history_.size() > MAX_SAMPLES)
                {
                    dc_phase_history_.erase(dc_phase_history_.begin(), dc_phase_history_.end() - MAX_SAMPLES);
                }
                if (dc_filt_history_.size() > MAX_SAMPLES)
                {
                    dc_filt_history_.erase(dc_filt_history_.begin(), dc_filt_history_.end() - MAX_SAMPLES);
                }
            }

            ImGui::Separator();
            // Explanation first, value last: the label stays put while only the trailing number
            // changes width (a value-first layout makes the text jump around as the digits change).
            ImGui::Text("phase error, raw this cycle: %+lld ns", static_cast<long long>(dc_disp_phase_ns_));
            ImGui::Text("filtered error, EMA the lock test watches: %+lld ns",
                        static_cast<long long>(dc_disp_filt_ns_));
            ImGui::Text("peak |phase|, recent spikes (~1s fade): %lld ns",
                        static_cast<long long>(dc.phase_peak_ns));
            ImGui::Text("samples since bring-up: %llu", static_cast<unsigned long long>(dc.samples));

            // Live plot: raw phase error (noisy) and the filtered EMA overlaid on one graph,
            // sharing a scale so the smoothing is visible against the raw jitter. Units: µs.
            ImVec4 const raw_col = ImGui::GetStyleColorVec4(ImGuiCol_PlotLines);
            ImGui::TextColored(raw_col, "raw"); ImGui::SameLine();
            ImGui::TextColored(COLOR_GREEN, "filtered (EMA)"); ImGui::SameLine();
            ImGui::TextDisabled("\xc2\xb5s");

            float lo = 0.0f, hi = 0.0f;   // include zero so the target line is always on screen
            for (float v : dc_phase_history_) { if (v < lo) { lo = v; } if (v > hi) { hi = v; } }
            for (float v : dc_filt_history_)  { if (v < lo) { lo = v; } if (v > hi) { hi = v; } }
            float span = hi - lo;
            if (span < 0.001f) { span = 1.0f; }
            lo -= span * 0.1f;
            hi += span * 0.1f;

            ImVec2 const plot_size(px(360.0f), px(90.0f));
            ImGui::PlotLines("##dc_phase", dc_phase_history_.data(),
                             static_cast<int>(dc_phase_history_.size()),
                             0, nullptr, lo, hi, plot_size);
            // Overlay the filtered series on the exact graph area PlotLines just used.
            if (dc_filt_history_.size() >= 2)
            {
                ImVec2 const rmin = ImGui::GetItemRectMin();
                ImVec2 const rmax = ImGui::GetItemRectMax();
                ImGuiStyle const& style = ImGui::GetStyle();
                float const gx0 = rmin.x + style.FramePadding.x;
                float const gy0 = rmin.y + style.FramePadding.y;
                float const gw  = (rmax.x - style.FramePadding.x) - gx0;
                float const gh  = (rmax.y - style.FramePadding.y) - gy0;
                ImDrawList* dl = ImGui::GetWindowDrawList();
                ImU32 const col = ImGui::GetColorU32(COLOR_GREEN);
                size_t const m = dc_filt_history_.size();
                float const dx = gw / static_cast<float>(m - 1);
                for (size_t i = 1; i < m; ++i)
                {
                    float const ya = gy0 + gh * (1.0f - (dc_filt_history_[i - 1] - lo) / (hi - lo));
                    float const yb = gy0 + gh * (1.0f - (dc_filt_history_[i]     - lo) / (hi - lo));
                    dl->AddLine(ImVec2(gx0 + dx * (i - 1), ya), ImVec2(gx0 + dx * i, yb), col, 1.4f);
                }
            }

            ImGui::Separator();
            ImGui::TextDisabled("Jitter injection (to exercise the PLL)");

            if (ImGui::SliderInt("master jitter (\xc2\xb5s)", &dc_master_jitter_us_, 0, 200))
            {
                session_.setMasterJitter(static_cast<int64_t>(dc_master_jitter_us_) * 1000);
            }
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("Delays each cyclic frame by a random 0..N \xc2\xb5s so the sampled\n"
                                  "DC phase is perturbed and the PLL must correct it.");
            }

#ifdef __linux__
            ImGui::BeginDisabled(not sim_proc_.running());
            if (ImGui::SliderInt("sim ref-clock jitter (\xc2\xb5s)", &dc_sim_jitter_us_, 0, 200))
            {
                sim_proc_.setClockJitter(0, static_cast<int64_t>(dc_sim_jitter_us_) * 1000);
            }
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("Adds zero-mean noise to the simulated reference slave's\n"
                                  "reported DC system time (node 0).");
            }
#endif
        }

        void renderDeviceDetail()
        {
            Device* slave = session_.selectedDevice();
            if (slave == nullptr)
            {
                ImGui::TextDisabled("Select a slave.");
                return;
            }

            ImGui::Text("%s", slave->name.c_str());
            ImGui::SameLine();
            if (slave->isMotor())
            {
                ImGui::TextColored(COLOR_DS402, "[DS402]");
                if (slave->is_emulated)
                {
                    ImGui::SameLine();
                }
            }
            if (slave->is_emulated)
            {
                ImGui::TextDisabled("[emulated]");
                if (ImGui::IsItemHovered())
                {
                    ImGui::SetTooltip("Device emulation (ESC config 0x141 bit 0): AL status\n"
                                      "mirrors AL control, so the AL error bit only echoes the\n"
                                      "master's ack request. It is filtered from the state display.");
                }
            }
            ImGui::TextDisabled("S%d  @%u  vendor 0x%08X  product 0x%08X",
                                slaveLabel(slave->index), slave->address, slave->vendor_id, slave->product_code);

            if (slave->has_coe)
            {
                // Override combo, built from the registry: slot 0 is "Auto" (follow
                // detection), then one entry per selectable profile.
                auto const& profiles = selectableProfiles();
                std::vector<char const*> labels{"Auto"};
                int current = 0;
                for (size_t i = 0; i < profiles.size(); ++i)
                {
                    labels.push_back(profiles[i].name);
                    if (profiles[i].profile == slave->forced_profile) { current = static_cast<int>(i + 1); }
                }
                ImGui::SetNextItemWidth(px(150.0f));
                if (ImGui::Combo("Profile", &current, labels.data(), static_cast<int>(labels.size())))
                {
                    if (current == 0) { slave->forceProfile(Profile::Unknown); }
                    else              { slave->forceProfile(profiles[current - 1].profile); }
                }
                ImGui::SameLine();
                ImGui::TextDisabled("(detected: %s)", profileInfo(slave->detected_profile).name);
            }

            // EtherCAT FSM state: slave-level, common to all tabs.
            ImGui::Separator();
            uint8_t al = session_.slaveAlStatus(slave->index);
            ImGui::TextUnformatted("EtherCAT:");
            ImGui::SameLine();
            if (al & AL_ERROR_BIT)
            {
                ImGui::TextColored(slaveStateColor(slave->index), "%s (error)", stateLabel(al));
            }
            else
            {
                ImGui::TextColored(slaveStateColor(slave->index), "%s", stateLabel(al));
            }
            for (auto const& btn : STATE_BUTTONS)
            {
                ImGui::SameLine();
                if (ImGui::SmallButton(btn.label))
                {
                    slave->requestState(static_cast<uint8_t>(btn.state));
                }
            }
            std::string state_error = session_.stateActionError(slave->index);
            if (not state_error.empty())
            {
                ImGui::TextColored(COLOR_RED, "%s", state_error.c_str());
            }

            ImGui::Separator();

            // Scope panel widget IDs by slave so per-widget ImGui state (text
            // edits, table scroll) does not bleed across slave selection.
            ImGui::PushID(slave->index);
            int applicable = 0;
            if (ImGui::BeginTabBar("##panels"))
            {
                for (auto& panel : panelsFor(slave->index))
                {
                    if (not panel->appliesTo(*slave))
                    {
                        continue;
                    }
                    ++applicable;
                    if (ImGui::BeginTabItem(panel->title()))
                    {
                        panel->render(session_, *slave);
                        ImGui::EndTabItem();
                    }
                }
                ImGui::EndTabBar();
            }
            ImGui::PopID();

            if (applicable == 0)
            {
                ImGui::TextDisabled("No applicable panels for this slave "
                                    "(no CoE mailbox / not a DS402 drive).");
            }
        }

        void renderDiagnostics(std::shared_ptr<const BusSnapshot> const& snap)
        {
            if (session_.isConnected() and session_.redundancyEnabled())
            {
                renderRedundancyStatus(snap and snap->redundancy_active);
            }
            if (bus_lost_)
            {
                ImGui::TextColored(COLOR_RED, "Bus communication lost (simulator/cable down)");
            }

            char const* reset_reason = nullptr;
            if (not session_.isConnected())
            {
                reset_reason = "Connect to a bus first";
            }
            if (smallButton("Reset error counters", Look::plain, reset_reason))
            {
                session_.clearErrorCounters();   // slaves + the GUI totals
            }
            ImGui::SameLine();
            ImGui::TextDisabled("totals auto-accumulate; slave counters auto-clear before saturation");

            ImGui::SeparatorText("Per-slave");
            if (snap and not snap->slaves.empty()
                and ImGui::BeginTable("##diag", 3,
                        ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp))
            {
                ImGui::TableSetupColumn("Slave / AL state", ImGuiTableColumnFlags_WidthFixed, px(220.0f));
                ImGui::TableSetupColumn("Ports  link / lost / rxerr");
                ImGui::TableSetupColumn("AL status code", ImGuiTableColumnFlags_WidthFixed, px(230.0f));
                ImGui::TableHeadersRow();
                for (int i = 0; i < static_cast<int>(snap->slaves.size()); ++i)
                {
                    SlaveSnapshot const& s = snap->slaves[i];
                    bool err = (s.al_status & AL_ERROR_BIT) != 0;

                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImVec4 sc = esmColor(s.al_status);
                    char const* suffix = "";
                    if (err) { suffix = "+ERR"; }
                    ImGui::TextColored(sc, "S%d  %s%s", slaveLabel(i), stateLabel(s.al_status), suffix);

                    ImGui::TableNextColumn();
                    for (int p = 0; p < 4; ++p)
                    {
                        char const* link = "down";
                        ImVec4 lc = COLOR_RED;
                        if (s.port_com[p]) { link = "up"; lc = COLOR_GREEN; }
                        if (p > 0) { ImGui::SameLine(); }
                        ImGui::TextColored(lc, "p%d:%s", p, link);
                        ImGui::SameLine();
                        // Totals since the last reset.
                        ImVec4 tc = ImVec4(0.70f, 0.72f, 0.76f, 1.0f);
                        if ((s.stats.lost_total[p] > 0) or (s.stats.rxerr_total[p] > 0)) { tc = COLOR_YELLOW; }
                        ImGui::TextColored(tc, "lost %llu rx %llu",
                                           static_cast<unsigned long long>(s.stats.lost_total[p]),
                                           static_cast<unsigned long long>(s.stats.rxerr_total[p]));
                    }
                    if (s.stats.saturated)
                    {
                        ImGui::SameLine();
                        ImGui::TextColored(COLOR_RED, "(saturated!)");
                    }

                    ImGui::TableNextColumn();
                    if (err)
                    {
                        ImGui::TextColored(COLOR_RED, "0x%04X %s", s.stats.al_status_code,
                                           ALStatus_to_string(s.stats.al_status_code));
                    }
                    else
                    {
                        ImGui::TextDisabled("\xe2\x80\x94");
                    }
                }
                ImGui::EndTable();
            }

            ImGui::SeparatorText("Event log");
            if (ImGui::SmallButton("Acknowledge all")) { event_log_.ackAll(); }
            ImGui::SameLine();
            if (ImGui::SmallButton("Clear log"))       { event_log_.clear(); }
            ImGui::SameLine();
            ImGui::TextDisabled("%zu entries", event_log_.entries().size());

            ImGui::BeginChild("##log", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders);
            auto const& entries = event_log_.entries();
            for (auto it = entries.rbegin(); it != entries.rend(); ++it)   // newest first
            {
                ImVec4 c = ImVec4(0.70f, 0.72f, 0.76f, 1.0f);
                if (it->severe) { c = COLOR_RED; }
                ImGui::TextDisabled("%s", it->when.c_str());
                ImGui::SameLine();
                ImGui::TextColored(c, "%s", it->text.c_str());
            }
            if (entries.empty())
            {
                ImGui::TextDisabled("no events yet");
            }
            ImGui::EndChild();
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
            panels.push_back(std::make_unique<EtherCATPanel>());
            panels.push_back(std::make_unique<PdoValuesPanel>());
            panels.push_back(std::make_unique<SdoPanel>());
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
        std::unordered_map<int, std::vector<std::unique_ptr<Panel>>> device_panels_;
        int  iface_index_ = 0;
        bool dc_enable_   = false;  // DC sync is opt-in
        int  cycle_ms_    = 1;
        bool detect_was_running_ = false;   // edge: auto-select once when a probe ends

        bool            show_privilege_dialog_ = false;
        PrivilegeHelper priv_;

        // The simulator: editor scene (all platforms) + child process (Linux).
        SimScene    scene_;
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
        // (~10 Hz) off the RT loop so they are readable; histories feed the overlaid plot.
        std::vector<float> dc_phase_history_;      // recent raw phase error (µs)
        std::vector<float> dc_filt_history_;       // recent filtered (EMA) error (µs)
        double             dc_next_sample_t_ = 0.0;  // next ImGui::GetTime() to sample at
        int64_t            dc_disp_phase_ns_ = 0;   // held raw value shown as text
        int64_t            dc_disp_filt_ns_  = 0;   // held filtered value shown as text
        int                dc_master_jitter_us_ = 0;  // injected master-side jitter slider
        int                dc_sim_jitter_us_    = 0;  // injected simulator ref-clock jitter slider

        EventLog     event_log_;
        TopologyView topo_view_;
        bool         bus_lost_ = false;  // sim died: slaves stale, render greyed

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
