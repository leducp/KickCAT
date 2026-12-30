#include "SimGraph.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

#include "Theme.h"

namespace kickcat::kickui
{
    namespace
    {
        constexpr float WIDTH    = 120.0f;
        constexpr float HEIGHT   = 64.0f;
        constexpr float COLUMN   = 176.0f;
        constexpr float ROW      = 108.0f;
        constexpr float MARGIN   = 24.0f;
        constexpr float SNAP     = 40.0f;
        constexpr float CANVAS_H = 360.0f;

        ImVec2 const MASTER{MARGIN, MARGIN};
        ImVec2 const MASTER_SIZE{90.0f, 104.0f};
        ImVec2 const NOM{MASTER.x + MASTER_SIZE.x, MASTER.y + HEIGHT / 2.0f};
        ImVec2 const RED{NOM.x, MASTER.y + 82.0f};
        ImVec2 const RED_SIZE{44.0f, 28.0f};     // what can be clicked, left of the port

        // Outward direction of the box face a port sits on.
        ImVec2 facing(int port)
        {
            switch (port)
            {
                case 0:
                {
                    return ImVec2(-1.0f, 0.0f);
                }
                case 1:
                {
                    return ImVec2(1.0f, 0.0f);
                }
                case 2:
                {
                    return ImVec2(0.0f, 1.0f);
                }
                default:
                {
                    return ImVec2(0.0f, -1.0f);
                }
            }
        }

        ImVec2 portPoint(SimSlave const& s, int port)
        {
            ImVec2 const out = facing(port);
            return ImVec2(s.x + WIDTH * (1.0f + out.x) / 2.0f, s.y + HEIGHT * (1.0f + out.y) / 2.0f);
        }

        float distance(ImVec2 a, ImVec2 b)
        {
            return std::hypot(a.x - b.x, a.y - b.y);
        }

        float distance(ImVec2 p, ImVec2 a, ImVec2 b)
        {
            float const length = distance(a, b);
            if (length <= 0.0f)
            {
                return distance(p, a);
            }
            float const t = std::clamp(((p.x - a.x) * (b.x - a.x) + (p.y - a.y) * (b.y - a.y)) / (length * length), 0.0f, 1.0f);
            return distance(p, ImVec2(a.x + t * (b.x - a.x), a.y + t * (b.y - a.y)));
        }

        // A cable leaves and enters its ports straight and turns at right angles, in scene units.
        std::vector<ImVec2> route(ImVec2 from, ImVec2 from_out, ImVec2 to, ImVec2 to_out)
        {
            constexpr float STUB = 14.0f;
            ImVec2 const a(from.x + from_out.x * STUB, from.y + from_out.y * STUB);
            ImVec2 const b(to.x + to_out.x * STUB, to.y + to_out.y * STUB);
            if (from_out.y != 0.0f)
            {
                // Along the column of the target, each port on its own lane.
                float const lane = b.x - 6.0f + from_out.y * 6.0f;
                return {from, a, ImVec2(lane, a.y), ImVec2(lane, b.y), b, to};
            }
            if ((to_out.y == 0.0f) and ((b.x - a.x) * from_out.x < 0.0f))
            {
                // The target is behind: around the boxes.
                float middle = (from.y + to.y) / 2.0f;
                if (std::abs(from.y - to.y) < HEIGHT + STUB)
                {
                    middle = std::max(from.y, to.y) + HEIGHT / 2.0f + STUB;
                }
                return {from, a, ImVec2(a.x, middle), ImVec2(b.x, middle), b, to};
            }
            return {from, a, ImVec2(a.x, b.y), b, to};
        }

        std::vector<ImVec2> cableOf(SimScene const& scene, std::vector<int> const& ports, int node)
        {
            SimSlave const& s = scene.slaves[node];
            ImVec2 from = NOM;
            ImVec2 out  = facing(1);
            if (s.parent >= 0)
            {
                from = portPoint(scene.slaves[s.parent], ports[node]);
                out  = facing(ports[node]);
            }
            return route(from, out, portPoint(s, s.entry_port), facing(s.entry_port));
        }

        // The redundant cable goes below the slaves, so it is never hidden behind one.
        std::vector<ImVec2> ringOf(SimScene const& scene)
        {
            ImVec2 const to  = portPoint(scene.slaves[scene.ring_slave], scene.ring_port);
            ImVec2 const out = facing(scene.ring_port);
            ImVec2 const end(to.x + 18.0f * out.x, to.y + 18.0f * out.y);
            float below = RED.y;
            for (SimSlave const& s : scene.slaves)
            {
                bool const between = (s.x + WIDTH > RED.x) and (s.x < std::max(end.x, to.x));
                if (between)
                {
                    below = std::max(below, s.y + HEIGHT);
                }
            }
            below += 24.0f;
            ImVec2 turn = end;
            if (scene.ring_port == 3)
            {
                turn.x += WIDTH / 2.0f + 18.0f;     // around the box
                return {RED, ImVec2(RED.x + 22.0f, RED.y), ImVec2(RED.x + 22.0f, below), ImVec2(turn.x, below), turn, end, to};
            }
            return {RED, ImVec2(RED.x + 22.0f, RED.y), ImVec2(RED.x + 22.0f, below), ImVec2(end.x, below), end, to};
        }

        std::string baseName(char const* path)
        {
            std::string name = path;
            std::size_t const slash = name.find_last_of('/');
            if (slash != std::string::npos)
            {
                name = name.substr(slash + 1);
            }
            std::size_t const dot = name.rfind(".json");
            if (dot != std::string::npos)
            {
                name = name.substr(0, dot);
            }
            return name;
        }

        std::string portName(int node, int port)
        {
            if (node == SimSlave::MASTER)
            {
                return "the NOM port";
            }
            if (node == SimSlave::RED)
            {
                return "the RED port";
            }
            return "S" + std::to_string(node) + " port " + std::to_string(port);
        }

        void drawPort(ImVec2 at, ImU32 fill, bool candidate)
        {
            float radius = px(4.5f);
            if (candidate)
            {
                radius = px(8.0f);
            }
            ImGui::GetWindowDrawList()->AddCircleFilled(at, radius, fill);
            ImGui::GetWindowDrawList()->AddCircle(at, radius, IM_COL32(0, 0, 0, 160));
        }
    }

    ImVec2 SimGraph::screen(ImVec2 v) const
    {
        return ImVec2(origin_.x + px(v.x), origin_.y + px(v.y));
    }

    ImVec2 SimGraph::pointOf(SimScene const& scene, SimPort at) const
    {
        if (at.node == SimSlave::MASTER)
        {
            return NOM;
        }
        if (at.node == SimSlave::RED)
        {
            return RED;
        }
        return portPoint(scene.slaves[at.node], at.port);
    }

    SimPort SimGraph::portAt(SimScene const& scene, ImVec2 at, float reach) const
    {
        SimPort best;
        auto consider = [&](SimPort port)
        {
            bool const same = (port.node == wire_.node) or ((port.node < 0) and (wire_.node != SimSlave::UNPLUGGED) and (wire_.node < 0));
            float const d = distance(pointOf(scene, port), at);
            if ((d < reach) and (not same))
            {
                reach = d;
                best  = port;
            }
        };
        consider({SimSlave::MASTER, 0});
        consider({SimSlave::RED, 0});
        for (int node = 0; node < static_cast<int>(scene.slaves.size()); ++node)
        {
            for (int port = 0; port < 4; ++port)
            {
                consider({node, port});
            }
        }
        return best;
    }

    // Slaves without a position go right of their parent, the branches below; the unplugged ones at the bottom.
    void SimGraph::layout(SimScene& scene)
    {
        std::vector<int> const ports = scene.assignedPorts();
        int const n = static_cast<int>(scene.slaves.size());
        auto place = [&](int node, float x, float y)
        {
            SimSlave& s = scene.slaves[node];
            bool taken = true;
            while (taken)
            {
                taken = false;
                for (int i = 0; i < n; ++i)
                {
                    SimSlave const& other = scene.slaves[i];
                    if ((i != node) and (other.x >= 0.0f) and (std::abs(other.x - x) < WIDTH) and (std::abs(other.y - y) < HEIGHT))
                    {
                        taken = true;
                    }
                }
                if (taken)
                {
                    y += ROW;
                }
            }
            s.x = x;
            s.y = y;
        };
        // Port 1 continues the line: placed first, it keeps the row.
        for (int pass : {1, 0})
        {
            bool placed = true;
            while (placed)
            {
                placed = false;
                for (int i = 0; i < n; ++i)
                {
                    SimSlave const& s = scene.slaves[i];
                    if ((s.x >= 0.0f) and (s.y >= 0.0f))
                    {
                        continue;
                    }
                    if (s.parent == SimSlave::MASTER)
                    {
                        place(i, MASTER.x + COLUMN, MASTER.y);
                        placed = true;
                    }
                    else if ((s.parent >= 0) and (scene.slaves[s.parent].x >= 0.0f) and ((pass == 0) or (ports[i] == 1)))
                    {
                        place(i, scene.slaves[s.parent].x + COLUMN, scene.slaves[s.parent].y);
                        placed = true;
                    }
                }
            }
        }
        for (int i = 0; i < n; ++i)
        {
            if ((scene.slaves[i].x < 0.0f) or (scene.slaves[i].y < 0.0f))
            {
                place(i, MASTER.x + COLUMN, MASTER.y + 2.0f * ROW);
            }
        }
    }

    // The candidate wiring replaces the scene's, or is refused with the reason.
    bool SimGraph::apply(SimScene& scene, SimScene const& candidate, char const* refused)
    {
        std::string const invalid = candidate.validate();
        if (not invalid.empty())
        {
            error_ = std::string(refused) + ": " + invalid + ".";
            return false;
        }
        scene = candidate;
        scene.freezePorts();
        error_.clear();
        return true;
    }

    SimGraph::Target SimGraph::findTarget(SimScene const& scene, int dragged, ImVec2 entry) const
    {
        std::vector<int> const ports = scene.assignedPorts();
        int const n = static_cast<int>(scene.slaves.size());
        int const spare = scene.freePort(dragged);   // takes the slave it goes in front of

        Target best;
        float nearest = SNAP;
        auto consider = [&](int parent, int port, ImVec2 at, int occupant)
        {
            float const d = distance(at, entry);
            bool const inserts = (occupant >= 0) and (occupant != dragged);
            if ((d >= nearest) or (inserts and (spare < 0)))
            {
                return;
            }
            nearest = d;
            best = {parent, port, -1, -1};
            if (inserts)
            {
                best.insert = occupant;
                best.spare  = spare;
            }
        };

        int root = -1;
        for (int i = 0; i < n; ++i)
        {
            if (scene.slaves[i].parent == SimSlave::MASTER)
            {
                root = i;
            }
        }
        consider(SimSlave::MASTER, 0, NOM, root);
        for (int node = 0; node < n; ++node)
        {
            if (scene.isInBranch(node, dragged))
            {
                continue;
            }
            for (int port = 0; port < 4; ++port)
            {
                if ((port == scene.slaves[node].entry_port) or ((node == scene.ring_slave) and (port == scene.ring_port)))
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
                consider(node, port, portPoint(scene.slaves[node], port), occupant);
            }
        }
        return best;
    }

    bool SimGraph::plug(SimScene& scene, int dragged, Target const& target)
    {
        SimSlave const& now = scene.slaves[dragged];
        if ((target.insert < 0) and (target.parent == now.parent)
            and ((target.parent < 0) or (target.port == scene.assignedPorts()[dragged])))
        {
            return false;
        }
        SimScene candidate = scene;
        SimSlave& moved = candidate.slaves[dragged];
        moved.parent      = target.parent;
        moved.parent_port = -1;
        if (target.parent >= 0)
        {
            moved.parent_port = target.port;
        }
        if (target.insert >= 0)
        {
            candidate.slaves[target.insert].parent      = dragged;
            candidate.slaves[target.insert].parent_port = target.spare;
        }
        return apply(scene, candidate, "Not plugged");
    }

    // A child on the new entry port takes the old one, so the slave keeps its ports distinct.
    bool SimGraph::setEntryPort(SimScene& scene, int node, int port)
    {
        int const old = scene.slaves[node].entry_port;
        if (old == port)
        {
            return false;
        }
        std::vector<int> const ports = scene.assignedPorts();
        SimScene candidate = scene;
        for (int i = 0; i < static_cast<int>(scene.slaves.size()); ++i)
        {
            if ((scene.slaves[i].parent == node) and (ports[i] == port))
            {
                candidate.slaves[i].parent_port = old;
            }
        }
        if ((scene.ring_slave == node) and (scene.ring_port == port))
        {
            candidate.ring_port = old;
        }
        candidate.slaves[node].entry_port = port;
        return apply(scene, candidate, "Entry port not changed");
    }

    void SimGraph::unplug(SimScene& scene)
    {
        if (pick_ == Pick::ring)
        {
            scene.ring_slave = -1;
            return;
        }
        scene.slaves[pick_node_].parent      = SimSlave::UNPLUGGED;
        scene.slaves[pick_node_].parent_port = -1;
    }

    bool SimGraph::menu(SimScene& scene)
    {
        if (not ImGui::BeginPopup("##scene_menu"))
        {
            return false;
        }
        bool changed = false;
        bool const plugged = (pick_ == Pick::ring) or ((pick_ != Pick::canvas) and (scene.slaves[pick_node_].parent != SimSlave::UNPLUGGED));
        if (pick_ == Pick::slave)
        {
            ImGui::TextDisabled("S%d entered through", pick_node_);
            for (int port = 0; port < 4; ++port)
            {
                char const* in = "";
                if (port == 0)
                {
                    in = " (IN)";
                }
                char item[32];
                std::snprintf(item, sizeof(item), "Port %d%s", port, in);
                if (ImGui::MenuItem(item, nullptr, scene.slaves[pick_node_].entry_port == port))
                {
                    changed |= setEntryPort(scene, pick_node_, port);
                }
            }
            ImGui::Separator();
        }
        if (pick_ == Pick::canvas)
        {
            if (ImGui::MenuItem("Add a slave here"))
            {
                SimSlave added;
                if (not scene.slaves.empty())
                {
                    std::snprintf(added.config, sizeof(added.config), "%s", scene.slaves.back().config);
                }
                added.parent = SimSlave::UNPLUGGED;
                added.x = std::max(0.0f, pick_at_.x - WIDTH / 2.0f);
                added.y = std::max(0.0f, pick_at_.y - HEIGHT / 2.0f);
                scene.slaves.push_back(added);
                changed = true;
            }
        }
        else if (ImGui::MenuItem("Unplug", nullptr, false, plugged))
        {
            unplug(scene);
            changed = true;
        }
        if ((pick_ == Pick::slave) and ImGui::MenuItem("Remove", nullptr, false, scene.slaves.size() > 1))
        {
            scene.remove(pick_node_);
            changed = true;
        }
        if (changed)
        {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
        return changed;
    }

    // A slave follows the mouse, its entry port snaps. A cable goes from the pressed port to the mouse.
    bool SimGraph::drag(SimScene& scene)
    {
        ImVec2 const mouse((ImGui::GetMousePos().x - origin_.x) / g_ui_scale, (ImGui::GetMousePos().y - origin_.y) / g_ui_scale);
        bool changed = false;
        hot_ = SimPort{};
        if (ImGui::IsWindowHovered() and (dragging_ < 0) and (not wiring()))
        {
            hot_ = portAt(scene, mouse, 10.0f);
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Left))
            {
                wire_ = hot_;
                error_.clear();
            }
        }
        if ((pressed_ >= 0) and ImGui::IsMouseDragging(ImGuiMouseButton_Left))
        {
            dragging_ = pressed_;
            pressed_  = -1;
        }
        if (dragging_ >= 0)
        {
            SimSlave& s = scene.slaves[dragging_];
            float const x = std::max(0.0f, mouse.x - grab_.x);
            float const y = std::max(0.0f, mouse.y - grab_.y);
            changed = (x != s.x) or (y != s.y);
            s.x = x;
            s.y = y;
            target_ = findTarget(scene, dragging_, portPoint(s, s.entry_port));
        }
        if (wiring() and ImGui::IsMouseDragging(ImGuiMouseButton_Left))
        {
            SimPort const at = portAt(scene, mouse, SNAP);
            target_ = {at.node, at.port, -1, -1};
        }
        if (ImGui::IsMouseDown(ImGuiMouseButton_Left))
        {
            return changed;
        }

        // Drop: plug into the snapped port, or just keep the new position.
        pressed_ = -1;
        if (target_.parent != SimSlave::UNPLUGGED)
        {
            if (dragging_ >= 0)
            {
                changed |= plug(scene, dragging_, target_);
            }
            if (wiring())
            {
                bool const plugged = scene.connect(wire_, {target_.parent, target_.port});
                changed |= plugged;
                if (not plugged)
                {
                    error_ = "Not plugged: the slaves would form a loop. Unplug one first.";
                }
            }
        }
        dragging_ = -1;
        wire_     = SimPort{};
        target_   = Target{};
        return changed;
    }

    void SimGraph::cables(SimScene const& scene, SimHooks const& live)
    {
        ImDrawList* drawing = ImGui::GetWindowDrawList();
        std::vector<int> const ports = scene.assignedPorts();
        ImVec2 const mouse = ImGui::GetMousePos();
        bool const over = ImGui::IsWindowHovered() and (dragging_ < 0) and (not wiring()) and (hot_.node == SimSlave::UNPLUGGED);
        bool const pulled = wiring() and ImGui::IsMouseDragging(ImGuiMouseButton_Left);
        auto draw = [&](std::vector<ImVec2> points, ImU32 ink, float width, bool dashes = false)
        {
            bool hit = false;
            points.erase(std::unique(points.begin(), points.end(), [](ImVec2 a, ImVec2 b) { return distance(a, b) < 0.5f; }), points.end());
            for (std::size_t i = 0; i < points.size(); ++i)
            {
                points[i] = screen(points[i]);
                hit = hit or (over and (i > 0) and (distance(mouse, points[i - 1], points[i]) < px(8.0f)));
            }
            if (hit)
            {
                width += 1.5f;
            }
            if (dashes)
            {
                dashed(drawing, points.data(), static_cast<int>(points.size()), ink, px(width));
            }
            else
            {
                drawing->AddPolyline(points.data(), static_cast<int>(points.size()), ink, ImDrawFlags_None, px(width));
            }
            return hit;
        };

        for (int i = 0; i < static_cast<int>(scene.slaves.size()); ++i)
        {
            SimSlave const& s = scene.slaves[i];
            if ((s.parent == SimSlave::UNPLUGGED) or ((s.parent >= 0) and (ports[i] < 0)))
            {
                continue;
            }
            SimPort const upstream{s.parent, std::max(ports[i], 0)};
            if (pulled and ((wire_ == upstream) or (wire_ == SimPort{i, s.entry_port})))
            {
                continue;
            }
            bool const broken = (live.broken_links != nullptr) and (s.parent >= 0)
                            and (live.broken_links->count({std::min(s.parent, i), std::max(s.parent, i)}) > 0);
            ImU32 ink = color::ACCENT;
            if (broken)
            {
                ink = color::BAD;
            }
            std::vector<ImVec2> const points = cableOf(scene, ports, i);
            if (draw(points, ink, 2.0f, broken))
            {
                hovered_      = Pick::cable;
                hovered_node_ = i;
            }
            if (broken)
            {
                std::size_t longest = 1;
                for (std::size_t k = 2; k < points.size(); ++k)
                {
                    if (distance(points[k - 1], points[k]) > distance(points[longest - 1], points[longest]))
                    {
                        longest = k;
                    }
                }
                ImVec2 const at = screen(ImVec2((points[longest - 1].x + points[longest].x) / 2.0f, (points[longest - 1].y + points[longest].y) / 2.0f));
                float const arm = px(6.0f);
                drawing->AddLine(ImVec2(at.x - arm, at.y - arm), ImVec2(at.x + arm, at.y + arm), color::BAD, px(2.5f));
                drawing->AddLine(ImVec2(at.x - arm, at.y + arm), ImVec2(at.x + arm, at.y - arm), color::BAD, px(2.5f));
            }
        }
        bool const ring_pulled = pulled and ((wire_.node == SimSlave::RED) or (wire_ == SimPort{scene.ring_slave, scene.ring_port}));
        if (scene.redundant() and (not ring_pulled))
        {
            if (draw(ringOf(scene), color::OK, 2.0f))
            {
                hovered_ = Pick::ring;
            }
        }

        // Where a drop would plug.
        ImU32 ink = color::OK;
        if (replaces(scene))
        {
            ink = color::WARN;
        }
        auto out = [](SimPort port)
        {
            if (port.node < 0)
            {
                return facing(1);
            }
            return facing(port.port);
        };
        bool const snapped = target_.parent != SimSlave::UNPLUGGED;
        SimPort const to{target_.parent, target_.port};
        if (pulled and snapped)
        {
            draw(route(pointOf(scene, wire_), out(wire_), pointOf(scene, to), out(to)), ink, 1.5f);
        }
        else if (pulled)
        {
            ImVec2 const at((mouse.x - origin_.x) / g_ui_scale, (mouse.y - origin_.y) / g_ui_scale);
            ImVec2 const from = pointOf(scene, wire_);
            ImVec2 corner(at.x, from.y);
            if (out(wire_).x == 0.0f)
            {
                corner = ImVec2(from.x, at.y);
            }
            draw({from, corner, at}, ink, 1.5f);
        }
        else if ((dragging_ >= 0) and snapped)
        {
            SimSlave const& s = scene.slaves[dragging_];
            draw(route(pointOf(scene, to), out(to), portPoint(s, s.entry_port), facing(s.entry_port)), ink, 1.5f);
        }
    }

    // The drop puts a cable in place of another one.
    bool SimGraph::replaces(SimScene const& scene) const
    {
        if (not wiring())
        {
            return target_.insert >= 0;
        }
        if (target_.parent >= 0)
        {
            bool const loose_entry = (scene.slaves[target_.parent].parent == SimSlave::UNPLUGGED) and (target_.port == scene.slaves[target_.parent].entry_port);
            return scene.portUsed(target_.parent, target_.port) and (not loose_entry);
        }
        if (target_.parent == SimSlave::RED)
        {
            return scene.redundant();
        }
        return (target_.parent == SimSlave::MASTER)
           and std::any_of(scene.slaves.begin(), scene.slaves.end(), [](SimSlave const& s) { return s.parent == SimSlave::MASTER; });
    }

    void SimGraph::toggleRing(SimScene& scene)
    {
        error_.clear();
        if (scene.redundant())
        {
            scene.ring_slave = -1;
            return;
        }
        for (int i = static_cast<int>(scene.slaves.size()) - 1; i >= 0; --i)
        {
            int const port = scene.freePort(i);
            if ((scene.slaves[i].parent != SimSlave::UNPLUGGED) and (port >= 0))
            {
                scene.ring_slave = i;
                scene.ring_port  = port;
                return;
            }
        }
        error_ = "No slave has a free port for the redundant cable";
    }

    bool SimGraph::master(SimScene& scene, bool editable)
    {
        ImDrawList* drawing = ImGui::GetWindowDrawList();
        ImVec2 const at  = screen(MASTER);
        ImVec2 const end(at.x + px(MASTER_SIZE.x), at.y + px(MASTER_SIZE.y));
        drawing->AddRectFilled(at, end, IM_COL32(22, 38, 58, 255), px(6.0f));
        drawing->AddRect(at, end, color::ACCENT, px(6.0f), 0, px(1.5f));
        drawing->AddText(ImVec2(at.x + px(10.0f), (at.y + end.y - ImGui::GetTextLineHeight()) / 2.0f), color::INK, "Master");
        auto name = [&](ImVec2 port, char const* text, ImU32 ink)
        {
            ImVec2 const size = ImGui::CalcTextSize(text);
            drawing->AddText(ImVec2(screen(port).x - size.x - px(10.0f), screen(port).y - size.y / 2.0f), ink, text);
        };
        name(NOM, "NOM", color::MUTED);
        bool const candidate = target_.parent == SimSlave::MASTER;
        ImU32 fill = color::ACCENT;
        if (candidate)
        {
            fill = color::OK;
        }
        drawPort(screen(NOM), fill, candidate or (hot_.node == SimSlave::MASTER) or (wire_.node == SimSlave::MASTER));

        ImGui::SetCursorScreenPos(screen(ImVec2(RED.x - RED_SIZE.x, RED.y - RED_SIZE.y / 2.0f)));
        // The end of a drag over the box is not a click.
        float const click = ImGui::GetIO().MouseDragThreshold;
        bool const toggled = ImGui::InvisibleButton("##red", ImVec2(px(RED_SIZE.x + 8.0f), px(RED_SIZE.y))) and editable
                         and (ImGui::GetIO().MouseDragMaxDistanceSqr[ImGuiMouseButton_Left] < click * click);
        if (toggled)
        {
            toggleRing(scene);
        }
        bool const hovered = ImGui::IsItemHovered();
        if (hovered)
        {
            hovered_ = Pick::ring;
        }
        if (editable and (not wiring()) and ImGui::IsItemActive() and ImGui::IsMouseDragging(ImGuiMouseButton_Left))
        {
            wire_ = {SimSlave::RED, 0};
            error_.clear();
        }
        char const* tip = "Redundant port. Click to plug it into the last slave, or drag it to a port: the slaves of the ring survive one broken cable";
        if (scene.redundant())
        {
            tip = "Redundant port. Click to unplug it, or drag it to another port";
        }
        if (editable)
        {
            ImGui::SetItemTooltip("%s", tip);
        }
        ImU32 ink = color::PANEL3;
        if (scene.redundant())
        {
            ink = color::OK;
        }
        ImU32 label = color::MUTED;
        bool const live_port = hovered or (wire_.node == SimSlave::RED) or (target_.parent == SimSlave::RED);
        if (live_port)
        {
            label = color::INK;
        }
        name(RED, "RED", label);
        drawPort(screen(RED), ink, live_port and editable);
        return toggled;
    }

    void SimGraph::slaves(SimScene& scene, SimHooks const& live)
    {
        bool const editable = not live.running;
        ImDrawList* drawing = ImGui::GetWindowDrawList();
        for (int i = 0; i < static_cast<int>(scene.slaves.size()); ++i)
        {
            SimSlave const& s = scene.slaves[i];
            ImVec2 const at = screen(ImVec2(s.x, s.y));
            ImVec2 const end(at.x + px(WIDTH), at.y + px(HEIGHT));
            ImGui::SetCursorScreenPos(at);
            ImGui::PushID(i);
            ImGui::InvisibleButton("##node", ImVec2(px(WIDTH), px(HEIGHT)));
            bool const hovered = ImGui::IsItemHovered();
            if (hovered)
            {
                hovered_      = Pick::slave;
                hovered_node_ = i;
            }
            if (editable and ImGui::IsItemActivated() and (not wiring()))
            {
                error_.clear();
                pressed_ = i;
                grab_ = ImVec2((ImGui::GetMousePos().x - at.x) / g_ui_scale, (ImGui::GetMousePos().y - at.y) / g_ui_scale);
                target_ = Target{};
            }
            if (hovered and (dragging_ < 0) and (not wiring()) and (hot_.node == SimSlave::UNPLUGGED))
            {
                char const* back = "";
                if (s.entry_port != 0)
                {
                    back = "\nNot entered through port 0: it processes the frame on the way back";
                }
                ImGui::SetTooltip("S%d  %s\nEntered through port %d%s", i, s.config, s.entry_port, back);
            }
            ImGui::PopID();

            ImU32 border = color::LINE;
            if (s.parent == SimSlave::UNPLUGGED)
            {
                border = color::WARN;
            }
            if (hovered or (dragging_ == i))
            {
                border = color::ACCENT;
            }
            drawing->AddRectFilled(at, end, color::PANEL2, px(6.0f));
            drawing->AddRect(at, end, border, px(6.0f), 0, px(1.5f));
            std::string const head = "S" + std::to_string(i);
            std::string const name = baseName(s.config);
            float const line = ImGui::GetTextLineHeight() + px(2.0f);
            float const top  = at.y + (px(HEIGHT) - 2.0f * line) / 2.0f;
            float const inset = px(8.0f);
            float const name_width = std::min(ImGui::CalcTextSize(name.c_str()).x, px(WIDTH) - 2.0f * inset);
            ImVec4 const clip(at.x + inset, at.y, end.x - inset, end.y);
            drawing->AddText(ImVec2(at.x + (px(WIDTH) - ImGui::CalcTextSize(head.c_str()).x) / 2.0f, top), color::INK, head.c_str());
            drawing->AddText(nullptr, 0.0f, ImVec2(at.x + (px(WIDTH) - name_width) / 2.0f, top + line), color::MUTED, name.c_str(), nullptr, 0.0f, &clip);

            for (int port = 0; port < 4; ++port)
            {
                bool const candidate = (target_.parent == i) and (target_.port == port);
                ImU32 fill = color::PANEL3;
                if (scene.portUsed(i, port))
                {
                    fill = color::ACCENT;
                }
                if ((port == s.entry_port) and (s.parent == SimSlave::UNPLUGGED))
                {
                    fill = color::WARN;
                }
                if ((i == scene.ring_slave) and (port == scene.ring_port))
                {
                    fill = color::OK;
                }
                if (candidate)
                {
                    fill = color::OK;
                    if (replaces(scene))
                    {
                        fill = color::WARN;
                    }
                }
                SimPort const here{i, port};
                drawPort(screen(portPoint(s, port)), fill, candidate or (hot_ == here) or (wire_ == here));
            }
        }
    }

    void SimGraph::clicks(SimScene& scene, SimHooks const& live, bool& changed)
    {
        if ((dragging_ >= 0) or wiring() or (not ImGui::IsWindowHovered()))
        {
            return;
        }
        if (live.running)
        {
            if ((hovered_ == Pick::cable) and (scene.slaves[hovered_node_].parent >= 0))
            {
                int const a = std::min(scene.slaves[hovered_node_].parent, hovered_node_);
                int const b = std::max(scene.slaves[hovered_node_].parent, hovered_node_);
                bool const broken = (live.broken_links != nullptr) and (live.broken_links->count({a, b}) > 0);
                char const* action = "break";
                if (broken)
                {
                    action = "repair";
                }
                ImGui::SetTooltip("Cable S%d - S%d: click to %s it", a, b, action);
                if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) and live.set_link_broken)
                {
                    live.set_link_broken(a, b, not broken);
                }
            }
            return;
        }
        bool const cable = (hovered_ == Pick::cable) or ((hovered_ == Pick::ring) and (not ImGui::IsAnyItemHovered()));
        if (hot_.node >= 0)
        {
            ImGui::SetTooltip("%s: drag to plug a cable", portName(hot_.node, hot_.port).c_str());
        }
        if (cable)
        {
            ImGui::SetTooltip("Double-click to unplug it");
        }
        if (cable and ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
        {
            pick_      = hovered_;
            pick_node_ = hovered_node_;
            unplug(scene);
            changed = true;
        }
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Right))
        {
            pick_      = hovered_;
            pick_node_ = hovered_node_;
            pick_at_   = ImVec2((ImGui::GetMousePos().x - origin_.x) / g_ui_scale, (ImGui::GetMousePos().y - origin_.y) / g_ui_scale);
            if (pick_ == Pick::none)
            {
                pick_ = Pick::canvas;
            }
            if ((pick_ != Pick::ring) or scene.redundant())
            {
                ImGui::OpenPopup("##scene_menu");
            }
        }
    }

    std::string SimGraph::hint(SimScene const& scene, SimHooks const& live) const
    {
        if (live.running)
        {
            return "Click a cable to break or repair it. Stop the simulator to change the wiring.";
        }
        if (wiring())
        {
            if (target_.parent == SimSlave::UNPLUGGED)
            {
                return "Drop the cable of " + portName(wire_.node, wire_.port) + " on another port.";
            }
            char const* instead = ".";
            if (replaces(scene))
            {
                instead = ", in place of the cable there.";
            }
            return "Release to plug " + portName(wire_.node, wire_.port) + " to " + portName(target_.parent, target_.port) + instead;
        }
        if (dragging_ < 0)
        {
            std::string const missing = scene.launchable();
            if (not missing.empty())
            {
                return missing + ".";
            }
            return "Drag from port to port to plug a cable, drag a box to move it. Right click to add, unplug or remove.";
        }
        if (target_.parent == SimSlave::UNPLUGGED)
        {
            return "Drop the entry port on a port to plug S" + std::to_string(dragging_) + " there, or anywhere to only move it.";
        }
        std::string where = "the master";
        if (target_.parent >= 0)
        {
            where = portName(target_.parent, target_.port);
        }
        if (target_.insert >= 0)
        {
            return "Release to put S" + std::to_string(dragging_) + " at " + where + ": S" + std::to_string(target_.insert)
                 + " moves behind it, on its port " + std::to_string(target_.spare) + ".";
        }
        return "Release to plug S" + std::to_string(dragging_) + " into " + where + ".";
    }

    bool SimGraph::render(SimScene& scene, SimHooks const& live)
    {
        layout(scene);
        int const n = static_cast<int>(scene.slaves.size());
        if (live.running or (dragging_ >= n) or (pressed_ >= n) or (wire_.node >= n))
        {
            dragging_ = -1;
            pressed_  = -1;
            wire_     = SimPort{};
            hot_      = SimPort{};
            target_   = Target{};
        }
        hovered_      = Pick::none;
        hovered_node_ = -1;

        ImGui::PushStyleColor(ImGuiCol_ChildBg, color::VIEW);
        ImGui::BeginChild("##sim_graph", ImVec2(0.0f, px(CANVAS_H)), ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar);
        ImGui::PopStyleColor();
        origin_ = ImGui::GetCursorScreenPos();
        ImVec2 const corner = ImGui::GetWindowPos();
        for (float y = px(20.0f); y < ImGui::GetWindowHeight(); y += px(20.0f))
        {
            for (float x = px(20.0f); x < ImGui::GetWindowWidth(); x += px(20.0f))
            {
                ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(corner.x + x, corner.y + y), ImVec2(corner.x + x + px(1.0f), corner.y + y + px(1.0f)), color::LINE);
            }
        }
        bool changed = false;
        if (not live.running)
        {
            changed = drag(scene);
        }
        cables(scene, live);
        changed |= master(scene, not live.running);
        slaves(scene, live);
        clicks(scene, live, changed);
        changed |= menu(scene);

        float right  = 0.0f;
        float bottom = 0.0f;
        for (SimSlave const& s : scene.slaves)
        {
            right  = std::max(right, s.x + WIDTH + MARGIN);
            bottom = std::max(bottom, s.y + HEIGHT + 2.0f * MARGIN);
        }
        ImGui::SetCursorScreenPos(origin_);
        ImGui::Dummy(ImVec2(px(right), px(bottom)));
        ImGui::EndChild();

        if (not error_.empty())
        {
            ImGui::TextColored(COLOR_RED, "%s", error_.c_str());
        }
        else
        {
            muted(hint(scene, live).c_str());
        }
        muted("Ports: 0 left (IN), 1 right, 2 bottom, 3 top");
        ImGui::SameLine();
        alignRight(ImGui::CalcTextSize("cable").x + ImGui::CalcTextSize("redundant").x + ImGui::CalcTextSize("broken").x + px(80.0f));
        legend("cable", color::ACCENT);
        ImGui::SameLine(0.0f, px(14.0f));
        legend("redundant", color::OK);
        ImGui::SameLine(0.0f, px(14.0f));
        legend("broken", color::BAD);
        return changed;
    }
}
