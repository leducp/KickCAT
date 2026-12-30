#include "TopologyView.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <unordered_map>
#include <fstream>

#include "BusSession.h"
#include "Theme.h"

namespace kickcat::kickui
{
    PortRouting computePortRouting(TopologyInfo const& topo)
    {
        int const N = static_cast<int>(topo.nodes.size());
        PortRouting r;
        r.upstream.assign(N, -1);
        r.parent_port.assign(N, -1);
        for (int i = 0; i < N; ++i)
        {
            for (int p = 0; p < 4; ++p)
            {
                if (topo.nodes[i].port_com[p]) { r.upstream[i] = p; break; }
            }
        }

        // Downstream ports in EtherCAT processing order (0 -> 3 -> 1 -> 2),
        // skipping the upstream/entry port. getTopology discovers children in
        // that same order, so child[k] leaves the parent by down[k] -- collecting
        // them numerically (1,2,3) mislabels branches (e.g. a port-3 branch
        // shown as port 1).
        static constexpr int PORT_ORDER[4] = {0, 3, 1, 2};
        for (int i = 0; i < N; ++i)
        {
            std::vector<int> down;
            for (int oi = 0; oi < 4; ++oi)
            {
                int p = PORT_ORDER[oi];
                if (topo.nodes[i].port_com[p] and (p != r.upstream[i])) { down.push_back(p); }
            }
            std::vector<int> children;
            for (int j = 0; j < N; ++j)
            {
                if ((j != i) and (topo.nodes[j].parent_address == topo.nodes[i].address))
                {
                    children.push_back(j);
                }
            }
            if ((topo.ring_exit >= 0) and (down.size() == children.size() + 1))
            {
                // The frame took it after the children seen before it left the bus.
                auto const before = std::count_if(children.begin(), children.end(), [&](int child) { return child < topo.ring_exit; });
                r.ring_node = i;
                r.ring_port = down[before];
                down.erase(down.begin() + before);
            }
            for (std::size_t k = 0; k < children.size(); ++k)
            {
                r.parent_port[children[k]] = 1;
                if (k < down.size())
                {
                    r.parent_port[children[k]] = down[k];
                }
            }
        }
        return r;
    }

    int parentIndex(TopologyInfo const& topo, int node)
    {
        for (int i = 0; i < static_cast<int>(topo.nodes.size()); ++i)
        {
            if ((i != node) and (topo.nodes[i].address == topo.nodes[node].parent_address))
            {
                return i;
            }
        }
        return -1;
    }

    LinkState linkState(TopologyInfo const& topo, int node)
    {
        int end  = node;
        int port = topo.routing.upstream[node];
        if (not topo.nodes[node].answers)
        {
            end  = parentIndex(topo, node);
            port = topo.routing.parent_port[node];
        }
        if ((end < 0) or not topo.nodes[end].answers)
        {
            return LinkState::unknown;
        }
        if ((port >= 0) and topo.nodes[end].port_com[port])
        {
            return LinkState::up;
        }
        return LinkState::down;
    }

    std::string cableName(TopologyInfo const& topo, int node, std::function<int(int)> const& label)
    {
        std::string const entry = "S" + std::to_string(label(node)) + " port " + std::to_string(std::max(topo.routing.upstream[node], 0));
        int const parent = parentIndex(topo, node);
        if (parent < 0)
        {
            return "Master - " + entry;
        }
        return "S" + std::to_string(label(parent)) + " port " + std::to_string(topo.routing.parent_port[node]) + " - " + entry;
    }

    namespace
    {
        bool ringUp(TopologyInfo const& topo)
        {
            return topo.nodes[topo.routing.ring_node].port_com[topo.routing.ring_port];
        }

        constexpr float NODE_WIDTH    = 118.0f;
        constexpr float NODE_HEIGHT   = 76.0f;
        constexpr float MASTER_WIDTH  = 90.0f;
        constexpr float MASTER_HEIGHT = 64.0f;
        constexpr float COLUMN        = 184.0f;
        constexpr float ROW           = 100.0f;

        void centered(ImDrawList* drawing, ImVec2 at, float width, ImU32 ink, char const* text)
        {
            std::string const shown = elided(text, width);
            drawing->AddText(ImVec2(at.x + (width - ImGui::CalcTextSize(shown.c_str()).x) / 2.0f, at.y), ink, shown.c_str());
        }

        float squaredDistance(ImVec2 p, ImVec2 a, ImVec2 b)
        {
            float const vx = b.x - a.x;
            float const vy = b.y - a.y;
            float const length = vx * vx + vy * vy;
            float t = 0.0f;
            if (length > 0.0f)
            {
                t = std::clamp(((p.x - a.x) * vx + (p.y - a.y) * vy) / length, 0.0f, 1.0f);
            }
            float const dx = p.x - (a.x + t * vx);
            float const dy = p.y - (a.y + t * vy);
            return dx * dx + dy * dy;
        }
    }

    bool TopologyView::linkBroken(Context const& context, int a, int b) const
    {
        if ((context.sim.broken_links == nullptr) or (a < 0) or (b < 0))
        {
            return false;
        }
        return context.sim.broken_links->count(std::make_pair(std::min(a, b), std::max(a, b))) > 0;
    }

    // Port 1 continues the line on the same row, the branches go below.
    void TopologyView::place(std::vector<std::vector<int>> const& children, int node, int column, int row, int& last_row)
    {
        spots_[node] = {column, row};
        last_row = std::max(last_row, row);
        bool first = true;
        for (int child : children[node])
        {
            int child_row = row;
            if (not first)
            {
                child_row = last_row + 1;
            }
            first = false;
            place(children, child, column + 1, child_row, last_row);
        }
    }

    void TopologyView::node(Context const& context, TopologyNode const& node, ImVec2 at)
    {
        ImVec2 const size(px(NODE_WIDTH), px(NODE_HEIGHT));
        ImGui::SetCursorScreenPos(at);
        ImGui::PushID(node.index);
        if (ImGui::InvisibleButton("##node", size))
        {
            context.open(node.index);
        }
        bool const hovered = ImGui::IsItemHovered();
        ImGui::SetItemTooltip("%s\nClick to open it, right click to set its state", node.name.c_str());
        if (ImGui::BeginPopupContextItem("##esm"))
        {
            ImGui::TextDisabled("S%d state", context.label(node.index));
            ImGui::Separator();
            for (auto const& btn : STATE_BUTTONS)
            {
                if (ImGui::MenuItem(btn.label, nullptr, false, context.locked == nullptr))
                {
                    context.session.requestSlaveState(node.index, static_cast<uint8_t>(btn.state));
                }
            }
            ImGui::EndPopup();
        }
        ImGui::PopID();

        uint8_t const al = context.session.slaveAlStatus(node.index);
        ImU32 fill = color::PANEL2;
        if (hovered)
        {
            fill = color::PANEL3;
        }
        ImDrawList* drawing = ImGui::GetWindowDrawList();
        ImVec2 const end(at.x + size.x, at.y + size.y);
        drawing->AddRectFilled(at, end, fill, px(6.0f));
        drawing->AddRect(at, end, ImGui::ColorConvertFloat4ToU32(esmColor(al, context.bus_lost)), px(6.0f), 0, px(2.0f));

        char head[32];
        std::snprintf(head, sizeof(head), "S%d @%u", context.label(node.index), node.address);
        std::string state = stateLabel(al);
        if (al & AL_ERROR_BIT)
        {
            state += " ERR";
        }
        if (context.bus_lost)
        {
            state = "unknown";
        }
        if (not node.answers)
        {
            state = "no answer";
        }
        float const inset = px(6.0f);
        float const line  = ImGui::GetTextLineHeight() + px(3.0f);
        float const top   = at.y + (size.y - 3.0f * line) / 2.0f + px(1.0f);
        centered(drawing, ImVec2(at.x + inset, top), size.x - 2.0f * inset, color::MUTED, head);
        centered(drawing, ImVec2(at.x + inset, top + line), size.x - 2.0f * inset, color::INK, node.name.c_str());
        centered(drawing, ImVec2(at.x + inset, top + 2.0f * line), size.x - 2.0f * inset, ImGui::ColorConvertFloat4ToU32(esmColor(al, context.bus_lost)), state.c_str());
    }

    void TopologyView::graph(Context const& context, TopologyInfo const& topo)
    {
        int const count = static_cast<int>(topo.nodes.size());
        std::vector<std::vector<int>> children(count);
        std::vector<int> roots;
        for (int i = 0; i < count; ++i)
        {
            int const parent = parentIndex(topo, i);
            if (parent < 0)
            {
                roots.push_back(i);
            }
            else
            {
                children[parent].push_back(i);
            }
        }
        for (auto& list : children)
        {
            std::stable_sort(list.begin(), list.end(), [&](int a, int b)
            {
                return (topo.routing.parent_port[a] == 1) and (topo.routing.parent_port[b] != 1);
            });
        }
        spots_.assign(count, Spot{});
        int last_row = 0;
        for (std::size_t i = 0; i < roots.size(); ++i)
        {
            int row = 0;
            if (i > 0)
            {
                row = last_row + 1;
            }
            place(children, roots[i], 0, row, last_row);
        }
        int columns = 1;
        for (Spot const& spot : spots_)
        {
            columns = std::max(columns, spot.column + 1);
        }

        float const left   = px(MASTER_WIDTH + COLUMN - NODE_WIDTH);
        float const width  = left + px(static_cast<float>(columns) * COLUMN - (COLUMN - NODE_WIDTH));
        float const height = px(static_cast<float>(last_row + 1) * ROW - (ROW - NODE_HEIGHT));
        float room = height + px(4.0f);
        int const ring_node = topo.routing.ring_node;
        bool const ring = context.session.redundancyEnabled() and (ring_node >= 0);
        if (ring)
        {
            room += px(26.0f);
        }
        if (width > ImGui::GetContentRegionAvail().x)
        {
            room += ImGui::GetStyle().ScrollbarSize;
        }
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
        ImGui::BeginChild("##topology", ImVec2(0.0f, room), ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        ImGui::PopStyleVar();
        ImDrawList* drawing = ImGui::GetWindowDrawList();
        ImVec2 const origin(ImGui::GetCursorScreenPos().x + px(1.0f), ImGui::GetCursorScreenPos().y + px(1.0f));
        auto spotAt = [&](int i)
        {
            return ImVec2(origin.x + left + px(static_cast<float>(spots_[i].column) * COLUMN), origin.y + px(static_cast<float>(spots_[i].row) * ROW));
        };

        struct Cable
        {
            int a;
            int b;
            std::array<ImVec2, 4> points;
        };
        std::vector<Cable> cables;
        auto const snap = context.session.snapshot();
        for (int i = 0; i < count; ++i)
        {
            int const parent = parentIndex(topo, i);
            ImVec2 const to(spotAt(i).x, spotAt(i).y + px(NODE_HEIGHT / 2.0f));
            ImVec2 from(origin.x + px(MASTER_WIDTH), origin.y + px(NODE_HEIGHT / 2.0f));
            int a = -1;
            if (parent >= 0)
            {
                from = ImVec2(spotAt(parent).x + px(NODE_WIDTH), spotAt(parent).y + px(NODE_HEIGHT / 2.0f));
                a = context.label(parent);
            }
            int const b = context.label(i);
            float const bend = from.x + px(14.0f);
            bool const branch = from.y != to.y;

            LinkState state = linkState(topo, i);
            if (linkBroken(context, a, b))
            {
                state = LinkState::down;
            }
            ImU32 ink = color::DIM;
            std::string text;
            if (state == LinkState::up)
            {
                ink = color::OK;
                if (branch)
                {
                    text = "port " + std::to_string(topo.routing.parent_port[i]);
                }
                int const entry = topo.routing.upstream[i];
                if (snap and (i < static_cast<int>(snap->slaves.size())) and (entry >= 0) and (snap->slaves[i].stats.lost_total[entry] > 0))
                {
                    ink  = color::WARN;
                    text = std::to_string(snap->slaves[i].stats.lost_total[entry]) + " lost";
                }
            }
            if (state == LinkState::down)
            {
                ink  = color::BAD;
                text = "no link";
            }
            if (state == LinkState::unknown)
            {
                text = "?";
            }
            std::array<ImVec2, 4> const points{from, ImVec2(bend, from.y), ImVec2(bend, to.y), to};
            if (state == LinkState::down)
            {
                dashed(drawing, points.data(), static_cast<int>(points.size()), ink, px(2.0f));
            }
            else if (branch)
            {
                drawing->AddPolyline(points.data(), static_cast<int>(points.size()), ink, ImDrawFlags_None, px(2.0f));
            }
            else
            {
                drawing->AddLine(from, to, ink, px(2.0f));
            }
            drawing->AddText(ImVec2(bend + px(4.0f), to.y - ImGui::GetTextLineHeight() - px(2.0f)), ink, text.c_str());
            cables.push_back({a, b, points});
        }

        ImVec2 const master(origin.x, origin.y + px((NODE_HEIGHT - MASTER_HEIGHT) / 2.0f));
        ImVec2 const master_end(master.x + px(MASTER_WIDTH), master.y + px(MASTER_HEIGHT));
        drawing->AddRectFilled(master, master_end, IM_COL32(22, 38, 58, 255), px(6.0f));
        drawing->AddRect(master, master_end, color::ACCENT, px(6.0f), 0, px(1.5f));
        centered(drawing, ImVec2(master.x, master.y + (px(MASTER_HEIGHT) - ImGui::GetTextLineHeight()) / 2.0f), px(MASTER_WIDTH), color::INK, "Master");

        if (ring)
        {
            ImVec2 const tail(spotAt(ring_node).x + px(NODE_WIDTH), spotAt(ring_node).y + px(NODE_HEIGHT * 0.75f));
            redundantCable(context, topo, tail, ImVec2(master.x + px(MASTER_WIDTH / 2.0f), master_end.y), origin.y + height + px(18.0f));
        }

        for (int i = 0; i < count; ++i)
        {
            node(context, topo.nodes[i], spotAt(i));
        }

        if (context.sim.running and ImGui::IsWindowHovered() and (not ImGui::IsAnyItemHovered())
            and ImGui::IsMouseClicked(ImGuiMouseButton_Right))
        {
            float best = px(10.0f) * px(10.0f);
            Cable const* picked = nullptr;
            for (Cable const& cable : cables)
            {
                for (std::size_t k = 1; k < cable.points.size(); ++k)
                {
                    float const distance = squaredDistance(ImGui::GetMousePos(), cable.points[k - 1], cable.points[k]);
                    if (distance < best)
                    {
                        best   = distance;
                        picked = &cable;
                    }
                }
            }
            if (picked != nullptr)
            {
                link_ctx_a_ = picked->a;
                link_ctx_b_ = picked->b;
                ImGui::OpenPopup("##link_ctx");
            }
        }
        cableMenu(context);
        ImGui::SetCursorScreenPos(origin);
        ImGui::Dummy(ImVec2(width, height));
        ImGui::EndChild();
    }

    void TopologyView::redundantCable(Context const& context, TopologyInfo const& topo, ImVec2 tail, ImVec2 master, float bottom)
    {
        // Between the box and the cables of its children.
        float const x = tail.x + px(7.0f);
        std::array<ImVec2, 5> const points{tail, ImVec2(x, tail.y), ImVec2(x, bottom), ImVec2(master.x, bottom), master};
        ImDrawList* drawing = ImGui::GetWindowDrawList();
        if (ringUp(topo) and (not context.bus_lost))
        {
            drawing->AddPolyline(points.data(), static_cast<int>(points.size()), color::OK, ImDrawFlags_None, px(2.0f));
        }
        else
        {
            ImU32 ink = color::BAD;
            if (context.bus_lost or (not topo.nodes[topo.routing.ring_node].answers))
            {
                ink = color::DIM;
            }
            dashed(drawing, points.data(), static_cast<int>(points.size()), ink, px(2.0f));
        }
        drawing->AddText(ImVec2(master.x + px(6.0f), bottom - ImGui::GetTextLineHeight() - px(2.0f)), color::MUTED, "RED");
    }

    std::string TopologyView::redundancyText(Context const& context, TopologyInfo const& topo, bool all_answer) const
    {
        std::string cut;
        for (int i = 0; i < static_cast<int>(topo.nodes.size()); ++i)
        {
            if (linkState(topo, i) == LinkState::down)
            {
                if (not cut.empty())
                {
                    cut += ", ";
                }
                cut += cableName(topo, i, context.label);
            }
        }
        if (cut.empty() and (topo.routing.ring_node >= 0) and (not ringUp(topo)))
        {
            return "The redundant cable is broken at the RED port - S" + std::to_string(context.label(topo.routing.ring_node)) + " port "
                 + std::to_string(topo.routing.ring_port) + ". The slaves are reached through the nominal port, without a backup.";
        }
        std::string text = "Cable redundancy active: the ring is broken";
        if (not cut.empty())
        {
            text += " at " + cut;
        }
        text += ".";
        if (all_answer)
        {
            text += " Every slave is still reached; a second break would cut some off.";
        }
        return text;
    }

    void TopologyView::cableMenu(Context const& context)
    {
        if (not ImGui::BeginPopup("##link_ctx"))
        {
            return;
        }
        if (link_ctx_a_ < 0)
        {
            ImGui::TextDisabled("The master cable is the tap itself, not a simulated wire");
        }
        else
        {
            ImGui::TextDisabled("Cable S%d - S%d", link_ctx_a_, link_ctx_b_);
            ImGui::Separator();
            bool const broken = linkBroken(context, link_ctx_a_, link_ctx_b_);
            char const* action = "Break";
            if (broken)
            {
                action = "Repair";
            }
            if (ImGui::MenuItem(action) and context.sim.set_link_broken)
            {
                context.sim.set_link_broken(link_ctx_a_, link_ctx_b_, not broken);
            }
        }
        ImGui::EndPopup();
    }

    void TopologyView::legend(Context const& context)
    {
        struct Item
        {
            ImU32 color;
            char const* label;
        };
        for (Item const& item : {Item{color::INIT, "INIT"}, Item{color::ACCENT, "PRE-OP"}, Item{color::WARN, "SAFE-OP"},
                                 Item{color::OK, "OP"}, Item{color::BAD, "Error"}})
        {
            dot(item.color);
            ImGui::SameLine(0.0f, px(5.0f));
            muted(item.label);
            ImGui::SameLine(0.0f, px(14.0f));
        }
        char const* ring = "Cable redundancy off";
        ImU32 ink = color::MUTED;
        if (context.session.redundancyEnabled())
        {
            ring = "Cable redundancy: ring closed";
            ink  = color::OK;
            if (context.session.redundancyActive())
            {
                ring = "Cable redundancy active";
                ink  = color::WARN;
            }
            if (context.bus_lost)
            {
                ring = "Cable redundancy: unknown";
                ink  = color::MUTED;
            }
        }
        alignRight(ImGui::CalcTextSize(ring).x);
        ImGui::TextColored(vec(ink), "%s", ring);
    }

    void TopologyView::buttons(Context const& context)
    {
        float const width = ImGui::CalcTextSize("RefreshExport").x + px(28.0f) + ImGui::GetStyle().ItemSpacing.x;
        alignRight(width);
        if (smallButton("Refresh", Look::plain, nullptr, "Read the links again from the slaves"))
        {
            context.session.refreshTopology();
        }
        ImGui::SameLine();
        if (smallButton("Export", Look::plain, nullptr, "Copy the wiring as text to the clipboard and to /tmp/kickui_topology.txt"))
        {
            exportText(context, context.session.topology());
        }
    }

    // Dump the configured (sim-editor) tree and the discovered (master-POV)
    // tree to the clipboard + /tmp/kickui_topology.txt, for side-by-side
    // comparison when the discovered wiring looks wrong.
    void TopologyView::exportText(Context const& context, TopologyInfo const& topo)
    {
        std::string out = "== Configured (sim editor) ==\n";
        {
            std::vector<int> ports = context.scene.assignedPorts();
            for (int i = 0; i < static_cast<int>(context.scene.slaves.size()); ++i)
            {
                SimSlave const& s = context.scene.slaves[i];
                char line[320];   // sized for the 256-byte config path
                if (s.parent == SimSlave::UNPLUGGED)
                {
                    std::snprintf(line, sizeof(line), "S%d  cfg=%s  not plugged\n", i, s.config);
                }
                else if (s.parent < 0)
                {
                    std::snprintf(line, sizeof(line), "S%d  cfg=%s  parent=master  port=0\n", i, s.config);
                }
                else
                {
                    int port = ports[i];
                    if (port < 0) { port = 1; }
                    std::snprintf(line, sizeof(line), "S%d  cfg=%s  parent=S%d  port=%d\n",
                                  i, s.config, s.parent, port);
                }
                out += line;
            }
        }

        out += "\n== Discovered (master POV) ==\n";
        int const N = static_cast<int>(topo.nodes.size());
        PortRouting const& routing = topo.routing;
        std::unordered_map<uint16_t, int> addr_to_index;   // for labelling the parent by its S#
        for (int i = 0; i < N; ++i)
        {
            addr_to_index[topo.nodes[i].address] = i;
        }
        for (int i = 0; i < N; ++i)
        {
            TopologyNode const& n = topo.nodes[i];
            auto pc = [&](int p) -> char const*
            {
                if (n.port_com[p])
                {
                    return "up";
                }
                if (n.port_loop[p])
                {
                    return "loop";
                }
                return "off";
            };
            char ports[80];
            std::snprintf(ports, sizeof(ports), "P0:%s P1:%s P2:%s P3:%s", pc(0), pc(1), pc(2), pc(3));
            char line[256];
            if (n.parent_address == n.address)
            {
                std::snprintf(line, sizeof(line), "S%d @%u  parent=master  %s  open=%d\n",
                              context.label(n.index), n.address, ports, n.open_ports);
            }
            else
            {
                int parent_label = context.label(addr_to_index[n.parent_address]);
                std::snprintf(line, sizeof(line), "S%d @%u  parent=S%d port=%d  %s  open=%d\n",
                              context.label(n.index), n.address, parent_label, routing.parent_port[i], ports, n.open_ports);
            }
            out += line;
        }
        if (not topo.valid and not topo.error.empty())
        {
            out += "(tree incomplete: " + topo.error + ")\n";
        }

        ImGui::SetClipboardText(out.c_str());
        std::ofstream f("/tmp/kickui_topology.txt");
        if (f) { f << out; }
        export_msg_ = "copied to clipboard + /tmp/kickui_topology.txt";
    }

    void TopologyView::render(Context const& context)
    {
        TopologyInfo const topo = context.session.topology();
        std::string silent;
        for (TopologyNode const& node : topo.nodes)
        {
            if (not node.answers)
            {
                if (not silent.empty())
                {
                    silent += ", ";
                }
                silent += "S" + std::to_string(context.label(node.index));
            }
        }
        if ((not silent.empty()) and (not context.bus_lost))
        {
            beginBox(Tone::bad);
            ImGui::Text("No answer from %s.", silent.c_str());
            endBox();
        }
        if (context.session.redundancyEnabled() and context.session.redundancyActive() and (not context.bus_lost))
        {
            beginBox(Tone::warn);
            ImGui::TextWrapped("%s", redundancyText(context, topo, silent.empty()).c_str());
            endBox();
        }

        beginCard("##topology_card");
        if (topo.nodes.empty())
        {
            note("No slaves discovered.");
        }
        else
        {
            if (not topo.valid and not topo.error.empty())
            {
                ImGui::TextColored(COLOR_YELLOW, "Wiring incomplete: %s", topo.error.c_str());
            }
            graph(context, topo);
            legend(context);
        }
        if (not export_msg_.empty())
        {
            muted(export_msg_.c_str());
        }
        endCard();
    }
}
