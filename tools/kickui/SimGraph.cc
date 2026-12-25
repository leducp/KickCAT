#include "SimGraph.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <vector>

#include "Theme.h"

namespace kickcat::kickui
{
    namespace
    {
        constexpr float BOX      = 78.0f;
        constexpr float STUB     = 14.0f;
        constexpr float CELL_W   = 150.0f;
        constexpr float CELL_H   = 130.0f;
        constexpr float MARGIN   = 24.0f;
        constexpr float SNAP     = 40.0f;
        constexpr float CANVAS_H = 380.0f;

        ImVec2 const MASTER{MARGIN, MARGIN};

        // Centre of a port on the box face it sits on, in scene units.
        ImVec2 portPoint(ImVec2 box, int port)
        {
            if (port == 0) { return ImVec2(box.x + BOX * 0.5f, box.y); }
            if (port == 1) { return ImVec2(box.x + BOX * 0.5f, box.y + BOX); }
            if (port == 2) { return ImVec2(box.x, box.y + BOX * 0.5f); }
            return ImVec2(box.x + BOX, box.y + BOX * 0.5f);
        }

        ImVec2 portStub(ImVec2 box, int port)
        {
            ImVec2 p = portPoint(box, port);
            if (port == 0) { p.y -= STUB; }
            if (port == 1) { p.y += STUB; }
            if (port == 2) { p.x -= STUB; }
            if (port == 3) { p.x += STUB; }
            return p;
        }

        ImVec2 boxOf(SimSlave const& s)
        {
            return ImVec2(s.x, s.y);
        }

        float distance(ImVec2 a, ImVec2 b)
        {
            return std::hypot(a.x - b.x, a.y - b.y);
        }

        std::string baseName(char const* path)
        {
            std::string name = path;
            size_t const slash = name.find_last_of('/');
            if (slash != std::string::npos)
            {
                name = name.substr(slash + 1);
            }
            size_t const dot = name.rfind(".json");
            if (dot != std::string::npos)
            {
                name = name.substr(0, dot);
            }
            return name;
        }
    }

    // Slaves without a position go below their parent, toward the face of the port they hang off.
    void SimGraph::layout(SimScene& scene)
    {
        std::vector<int> const ports = scene.assignedPorts();
        int const n = static_cast<int>(scene.slaves.size());
        bool placed_one = true;
        while (placed_one)
        {
            placed_one = false;
            for (int i = 0; i < n; ++i)
            {
                SimSlave& s = scene.slaves[i];
                if ((s.x >= 0.0f) and (s.y >= 0.0f))
                {
                    continue;
                }
                if (s.parent < 0)
                {
                    s.x = MASTER.x;
                    s.y = MASTER.y + CELL_H;
                    placed_one = true;
                    continue;
                }
                SimSlave const& parent = scene.slaves[s.parent];
                if ((parent.x < 0.0f) or (parent.y < 0.0f))
                {
                    continue;
                }
                s.x = parent.x;
                if (ports[i] == 2)
                {
                    s.x -= CELL_W;
                }
                if (ports[i] == 3)
                {
                    s.x += CELL_W;
                }
                s.x = std::max(s.x, MARGIN);
                s.y = parent.y + CELL_H;
                bool taken = true;
                while (taken)
                {
                    taken = false;
                    for (int j = 0; j < n; ++j)
                    {
                        if ((j != i) and (scene.slaves[j].x >= 0.0f) and (std::fabs(scene.slaves[j].x - s.x) < BOX)
                            and (std::fabs(scene.slaves[j].y - s.y) < BOX))
                        {
                            taken = true;
                        }
                    }
                    if (taken)
                    {
                        s.x += CELL_W;
                    }
                }
                placed_one = true;
            }
        }
    }

    SimGraph::Target SimGraph::findTarget(SimScene const& scene, int dragged, ImVec2 entry, ImVec2 origin) const
    {
        std::vector<int> const ports = scene.assignedPorts();
        int const n = static_cast<int>(scene.slaves.size());

        int const spare = scene.freePort(dragged);   // takes the slave it goes in front of

        Target best;
        float best_d = px(SNAP);
        auto consider = [&](int parent, int port, ImVec2 at, int occupant)
        {
            ImVec2 const screen(origin.x + px(at.x), origin.y + px(at.y));
            float const d = distance(screen, entry);
            if (d >= best_d)
            {
                return;
            }
            if ((occupant >= 0) and (occupant != dragged) and (spare < 0))
            {
                return;
            }
            best_d = d;
            best.parent = parent;
            best.port   = port;
            best.insert = -1;
            best.spare  = -1;
            if ((occupant >= 0) and (occupant != dragged))
            {
                best.insert = occupant;
                best.spare  = spare;
            }
        };

        int root = -1;
        for (int i = 0; i < n; ++i)
        {
            if (scene.slaves[i].parent < 0)
            {
                root = i;
            }
        }
        consider(-1, 0, portPoint(MASTER, 1), root);
        for (int node = 0; node < n; ++node)
        {
            if (scene.isInBranch(node, dragged))
            {
                continue;
            }
            for (int port = 0; port < 4; ++port)
            {
                if (port == scene.slaves[node].entry_port)
                {
                    continue;
                }
                int occupant = -1;
                for (int i = 0; i < n; ++i)
                {
                    if ((scene.slaves[i].parent == node) and (ports[i] == port))
                    {
                        occupant = i;
                    }
                }
                consider(node, port, portPoint(boxOf(scene.slaves[node]), port), occupant);
            }
        }
        return best;
    }

    bool SimGraph::apply(SimScene& scene, int dragged, Target const& target)
    {
        SimSlave& d = scene.slaves[dragged];
        if ((target.insert < 0) and (target.parent == d.parent))
        {
            int const current = scene.assignedPorts()[dragged];
            if ((target.parent < 0) or (target.port == current))
            {
                return false;
            }
        }
        std::vector<SimSlave> const before = scene.slaves;
        d.parent = target.parent;
        d.parent_port = -1;
        if (target.parent >= 0)
        {
            d.parent_port = target.port;
        }
        if (target.insert >= 0)
        {
            SimSlave& moved = scene.slaves[target.insert];
            moved.parent      = dragged;
            moved.parent_port = target.spare;
        }
        std::string const invalid = scene.validate();
        if (not invalid.empty())
        {
            scene.slaves = before;
            error_ = "Not re-plugged: " + invalid + ".";
            return false;
        }
        scene.freezePorts();
        error_.clear();
        return true;
    }

    // A child on the new entry port takes the old one, so the slave keeps its ports distinct.
    bool SimGraph::setEntryPort(SimScene& scene, int node, int port)
    {
        SimSlave& s = scene.slaves[node];
        if (s.entry_port == port)
        {
            return false;
        }
        std::vector<int> const ports = scene.assignedPorts();
        for (int i = 0; i < static_cast<int>(scene.slaves.size()); ++i)
        {
            if ((scene.slaves[i].parent == node) and (ports[i] == port))
            {
                scene.slaves[i].parent_port = s.entry_port;
            }
        }
        std::vector<SimSlave> const before = scene.slaves;
        s.entry_port = port;
        std::string const invalid = scene.validate();
        if (not invalid.empty())
        {
            scene.slaves = before;
            error_ = "Entry port not changed: " + invalid + ".";
            return false;
        }
        scene.freezePorts();
        error_.clear();
        return true;
    }

    std::string SimGraph::hint(bool editable) const
    {
        if (not editable)
        {
            return "Stop the simulator to edit the wiring.";
        }
        if (dragging_ < 0)
        {
            return "Drag a slave to move it. Drop its entry port on a port to plug it there.";
        }
        if (target_.parent == -2)
        {
            return "Drop the entry port on a port to plug S" + std::to_string(dragging_) + " there, or anywhere to only move it.";
        }
        std::string where = "the master";
        if (target_.parent >= 0)
        {
            where = "S" + std::to_string(target_.parent) + " port " + std::to_string(target_.port);
        }
        if (target_.insert >= 0)
        {
            return "Release to put S" + std::to_string(dragging_) + " at " + where + ": S" + std::to_string(target_.insert)
                 + " moves behind it, on its port " + std::to_string(target_.spare) + ".";
        }
        return "Release to plug S" + std::to_string(dragging_) + " into " + where + ".";
    }

    bool SimGraph::render(SimScene& scene, bool editable, bool expert)
    {
        bool changed = false;
        layout(scene);
        int const n = static_cast<int>(scene.slaves.size());
        if ((dragging_ >= n) or (pressed_ >= n))
        {
            dragging_ = -1;
            pressed_  = -1;
        }
        if ((pressed_ >= 0) and editable and ImGui::IsMouseDragging(ImGuiMouseButton_Left))
        {
            dragging_ = pressed_;
            pressed_  = -1;
        }
        std::vector<int> ports = scene.assignedPorts();

        ImGui::PushStyleColor(ImGuiCol_ChildBg, color::VIEW);
        ImGui::BeginChild("##sim_graph", ImVec2(0.0f, px(CANVAS_H)), ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar);
        ImGui::PopStyleColor();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        ImVec2 const origin = ImGui::GetCursorScreenPos();
        auto screen = [&](ImVec2 v)
        {
            return ImVec2(origin.x + px(v.x), origin.y + px(v.y));
        };

        // Candidate while dragging: the dragged slave follows the mouse, its entry port snaps.
        ImVec2 const mouse = ImGui::GetMousePos();
        if ((dragging_ >= 0) and editable)
        {
            SimSlave& d = scene.slaves[dragging_];
            float const x = (mouse.x - origin.x) / g_ui_scale - grab_.x;
            float const y = (mouse.y - origin.y) / g_ui_scale - grab_.y;
            if ((x != d.x) or (y != d.y))
            {
                d.x = std::max(0.0f, x);
                d.y = std::max(MASTER.y + BOX, y);
                changed = true;
            }
            target_ = findTarget(scene, dragging_, screen(portPoint(boxOf(d), d.entry_port)), origin);
        }

        // Cables: from the parent's port to the child's entry port.
        float const line = px(2.0f);
        for (int i = 0; i < n; ++i)
        {
            SimSlave const& s = scene.slaves[i];
            ImVec2 from_box = MASTER;
            int from_port = 1;
            if (s.parent >= 0)
            {
                from_box  = boxOf(scene.slaves[s.parent]);
                from_port = ports[i];
            }
            if (from_port < 0)
            {
                continue;
            }
            std::array<ImVec2, 4> pts{screen(portPoint(from_box, from_port)), screen(portStub(from_box, from_port)),
                                      screen(portStub(boxOf(s), s.entry_port)), screen(portPoint(boxOf(s), s.entry_port))};
            ImU32 ink = color::ACCENT;
            if (s.entry_port != 0)
            {
                ink = color::WARN;
            }
            dl->AddPolyline(pts.data(), static_cast<int>(pts.size()), ink, ImDrawFlags_None, line);
        }
        if ((dragging_ >= 0) and (target_.parent != -2))
        {
            ImVec2 from_box = MASTER;
            int from_port = 1;
            if (target_.parent >= 0)
            {
                from_box  = boxOf(scene.slaves[target_.parent]);
                from_port = target_.port;
            }
            SimSlave const& d = scene.slaves[dragging_];
            ImU32 ink = color::OK;
            if (target_.insert >= 0)
            {
                ink = color::WARN;
            }
            dl->AddLine(screen(portStub(from_box, from_port)), screen(portStub(boxOf(d), d.entry_port)), ink, px(1.5f));
        }

        ImVec2 const mtl = screen(MASTER);
        ImVec2 const mbr(mtl.x + px(BOX), mtl.y + px(BOX));
        dl->AddRectFilled(mtl, mbr, IM_COL32(22, 38, 58, 255), px(6.0f));
        dl->AddRect(mtl, mbr, color::ACCENT, px(6.0f), 0, px(1.5f));
        ImVec2 const msz = ImGui::CalcTextSize("Master");
        dl->AddText(ImVec2(mtl.x + (px(BOX) - msz.x) * 0.5f, mtl.y + (px(BOX) - msz.y) * 0.5f), color::INK, "Master");

        auto drawPort = [&](ImVec2 at, ImU32 fill, bool candidate)
        {
            float r = px(5.0f);
            if (candidate)
            {
                r = px(8.0f);
            }
            dl->AddCircleFilled(at, r, fill);
            dl->AddCircle(at, r, IM_COL32(0, 0, 0, 160));
        };
        bool const master_candidate = (dragging_ >= 0) and (target_.parent == -1);
        ImU32 master_port = color::ACCENT;
        if (master_candidate)
        {
            master_port = color::OK;
            if (target_.insert >= 0)
            {
                master_port = color::WARN;
            }
        }
        drawPort(screen(portPoint(MASTER, 1)), master_port, master_candidate);

        float extent_x = MASTER.x + BOX;
        float extent_y = MASTER.y + BOX;
        for (int i = 0; i < n; ++i)
        {
            SimSlave& s = scene.slaves[i];
            ImVec2 const tl = screen(boxOf(s));
            ImVec2 const br(tl.x + px(BOX), tl.y + px(BOX));
            extent_x = std::max(extent_x, s.x + BOX + STUB);
            extent_y = std::max(extent_y, s.y + BOX + STUB);

            ImGui::SetCursorScreenPos(tl);
            ImGui::PushID(i);
            ImGui::InvisibleButton("##node", ImVec2(px(BOX), px(BOX)), ImGuiButtonFlags_EnableNav);
            bool const hovered = ImGui::IsItemHovered();
            if (editable and ImGui::IsItemActivated())
            {
                error_.clear();
                pressed_ = i;
                grab_ = ImVec2((mouse.x - tl.x) / g_ui_scale, (mouse.y - tl.y) / g_ui_scale);
                target_ = Target{};
            }
            if (editable and expert and ImGui::BeginPopupContextItem("##entry"))
            {
                ImGui::TextDisabled("S%d entered through", i);
                ImGui::Separator();
                for (int port = 0; port < 4; ++port)
                {
                    char const* in = "";
                    if (port == 0)
                    {
                        in = " (IN)";
                    }
                    char item[32];
                    std::snprintf(item, sizeof(item), "Port %d%s", port, in);
                    if (ImGui::MenuItem(item, nullptr, s.entry_port == port))
                    {
                        changed |= setEntryPort(scene, i, port);
                        ports = scene.assignedPorts();
                    }
                }
                ImGui::EndPopup();
            }
            ImGui::PopID();

            ImU32 border = color::LINE;
            if (hovered or (dragging_ == i))
            {
                border = color::ACCENT;
            }
            dl->AddRectFilled(tl, br, color::PANEL, px(6.0f));
            dl->AddRect(tl, br, border, px(6.0f), 0, px(1.5f));
            char head[16];
            std::snprintf(head, sizeof(head), "S%d", i);
            std::string const name = baseName(s.config);
            ImVec2 const hsz = ImGui::CalcTextSize(head);
            float const lh = ImGui::GetTextLineHeight();
            float const top = tl.y + (px(BOX) - 2.0f * lh) * 0.5f;
            dl->AddText(ImVec2(tl.x + (px(BOX) - hsz.x) * 0.5f, top), color::INK, head);
            ImVec4 const clip(tl.x + px(4.0f), tl.y, br.x - px(4.0f), br.y);
            ImVec2 const nsz = ImGui::CalcTextSize(name.c_str());
            float name_x = tl.x + (px(BOX) - nsz.x) * 0.5f;
            name_x = std::max(name_x, tl.x + px(4.0f));
            dl->AddText(nullptr, 0.0f, ImVec2(name_x, top + lh), color::MUTED, name.c_str(), nullptr, 0.0f, &clip);

            for (int port = 0; port < 4; ++port)
            {
                bool used = (port == s.entry_port);
                for (int c = 0; c < n; ++c)
                {
                    if ((scene.slaves[c].parent == i) and (ports[c] == port))
                    {
                        used = true;
                    }
                }
                bool const candidate = (dragging_ >= 0) and (target_.parent == i) and (target_.port == port);
                ImU32 fill = color::PANEL3;
                if (used)
                {
                    fill = color::ACCENT;
                }
                if (candidate)
                {
                    fill = color::OK;
                    if (target_.insert >= 0)
                    {
                        fill = color::WARN;
                    }
                }
                drawPort(screen(portPoint(boxOf(s), port)), fill, candidate);
            }
            if (hovered and (dragging_ < 0))
            {
                if (s.entry_port == 0)
                {
                    ImGui::SetTooltip("S%d  %s\nentered through port 0 (IN)", i, s.config);
                }
                else
                {
                    ImGui::SetTooltip("S%d  %s\nentered through port %d, not 0: it processes the frame on the way back",
                                      i, s.config, s.entry_port);
                }
            }
        }

        // Drop: plug into the snapped port, or just keep the new position.
        if (not ImGui::IsMouseDown(ImGuiMouseButton_Left))
        {
            pressed_ = -1;
        }
        if ((dragging_ >= 0) and not ImGui::IsMouseDown(ImGuiMouseButton_Left))
        {
            if (editable and (target_.parent != -2))
            {
                changed |= apply(scene, dragging_, target_);
            }
            dragging_ = -1;
            target_ = Target{};
        }

        ImGui::SetCursorScreenPos(origin);
        ImGui::Dummy(ImVec2(px(extent_x + MARGIN), px(extent_y + MARGIN)));
        ImGui::EndChild();

        if (not error_.empty())
        {
            ImGui::TextColored(COLOR_RED, "%s", error_.c_str());
        }
        else
        {
            note(hint(editable).c_str());
        }
        return changed;
    }
}
