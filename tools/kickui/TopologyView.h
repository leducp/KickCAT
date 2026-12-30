#ifndef KICKCAT_TOOLS_KICKUI_TOPOLOGY_VIEW_H
#define KICKCAT_TOOLS_KICKUI_TOPOLOGY_VIEW_H

#include <functional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "imgui.h"

#include "BusProtocol.h"
#include "Simulator.h"

namespace kickcat::kickui
{
    class BusSession;

    PortRouting computePortRouting(TopologyInfo const& topo);

    int parentIndex(TopologyInfo const& topo, int node);   // -1 = the master

    // State of the cable feeding a node, told by the node, else by its parent. Unknown when neither answers.
    enum class LinkState { up, down, unknown };
    LinkState linkState(TopologyInfo const& topo, int node);
    // The cable feeding a node, by its two ends. label: scan index to the displayed S#.
    std::string cableName(TopologyInfo const& topo, int node, std::function<int(int)> const& label);

    // The discovered wiring, drawn left to right: boxes, cables, break marks, and the menus on both.
    class TopologyView
    {
    public:
        // Wiring back into the simulator (all optional: inactive without a sim).
        struct SimHooks
        {
            bool running = false;
            std::set<std::pair<int, int>> const* broken_links = nullptr;   // sim S# pairs (a<b)
            std::function<void(int, int, bool)>  set_link_broken;          // sim S# pair -> break/heal
        };

        struct Context
        {
            BusSession&              session;
            SimScene const&          scene;
            std::function<int(int)>  label;     // scan index to the displayed S#
            std::function<void(int)> open;      // a slave was clicked
            bool                     bus_lost;  // greys the states: stale ones must not look live
            SimHooks                 sim;
        };

        // Refresh and Export, right aligned.
        void buttons(Context const& context);
        // What does not answer, then the graph and its legend.
        void render(Context const& context);

    private:
        struct Spot
        {
            int column = 0;
            int row    = 0;
        };

        bool linkBroken(Context const& context, int a, int b) const;
        void place(std::vector<std::vector<int>> const& children, int node, int column, int row, int& last_row);
        void graph(Context const& context, TopologyInfo const& topo);
        void node(Context const& context, TopologyNode const& node, ImVec2 at);
        void redundantCable(Context const& context, TopologyInfo const& topo, ImVec2 tail, ImVec2 master, float bottom);
        std::string redundancyText(Context const& context, TopologyInfo const& topo, bool all_answer) const;
        void cableMenu(Context const& context);
        void legend(Context const& context);
        void exportText(Context const& context, TopologyInfo const& topo);

        std::vector<Spot> spots_;       // per node
        std::string export_msg_;        // confirmation after Export
        int  link_ctx_a_ = -1;          // cable picked for the break/heal popup, -1 = the master
        int  link_ctx_b_ = -1;
    };
}

#endif
