#ifndef KICKCAT_TOOLS_KICKUI_SIM_GRAPH_H
#define KICKCAT_TOOLS_KICKUI_SIM_GRAPH_H

#include <string>

#include "imgui.h"

#include "Simulator.h"

namespace kickcat::kickui
{
    // The simulated bus as a node graph, left to right. Stopped: drag from port to port to plug a cable,
    // drag a slave to move it, or drop its entry port on a port to plug it there (on a port in use it goes
    // in front of the slave there), right click for the rest. Running: click a
    // cable to break or repair it. Ports: 0 left (IN), 1 right, 2 bottom, 3 top.
    class SimGraph
    {
    public:
        // True when the wiring or a position changed this frame.
        bool render(SimScene& scene, SimHooks const& live);

        // Forget a refused edit's message, e.g. when another scene is loaded.
        void clearMessage() { error_.clear(); }

    private:
        struct Target
        {
            int parent = SimSlave::UNPLUGGED;   // where the drop plugs it, UNPLUGGED = nowhere
            int port   = -1;
            int insert = -1;   // slave moving behind the dragged one, -1 = the port is free
            int spare  = -1;   // dragged slave's port that takes it
        };

        // What the mouse picked in the graph: a slave, a cable (named by its child), the ring, or the canvas.
        enum class Pick
        {
            none,
            slave,
            cable,
            ring,
            canvas,
        };

        void layout(SimScene& scene);
        Target findTarget(SimScene const& scene, int dragged, ImVec2 entry) const;
        ImVec2 pointOf(SimScene const& scene, SimPort at) const;
        // The nearest port the cable being pulled can go to, any port when none is.
        SimPort portAt(SimScene const& scene, ImVec2 at, float reach) const;
        bool wiring() const { return wire_.node != SimSlave::UNPLUGGED; }
        bool replaces(SimScene const& scene) const;
        bool apply(SimScene& scene, SimScene const& candidate, char const* refused);
        bool plug(SimScene& scene, int dragged, Target const& target);
        bool setEntryPort(SimScene& scene, int node, int port);
        void unplug(SimScene& scene);   // what pick_ names
        bool menu(SimScene& scene);
        bool drag(SimScene& scene);
        void cables(SimScene const& scene, SimHooks const& live);
        void slaves(SimScene& scene, SimHooks const& live);
        bool master(SimScene& scene, bool editable);
        void toggleRing(SimScene& scene);
        void clicks(SimScene& scene, SimHooks const& live, bool& changed);
        std::string hint(SimScene const& scene, SimHooks const& live) const;

        ImVec2 screen(ImVec2 scene_point) const;

        ImVec2      origin_{0.0f, 0.0f};    // of the canvas, on screen
        int         pressed_  = -1;         // pressed, not dragged yet: a click alone never re-plugs
        int         dragging_ = -1;
        SimPort     wire_;                  // port a cable is pulled from
        SimPort     hot_;                   // port under the mouse
        ImVec2      grab_{0.0f, 0.0f};
        Target      target_;
        Pick        hovered_ = Pick::none;
        int         hovered_node_ = -1;
        Pick        pick_ = Pick::none;     // what the open menu is about
        int         pick_node_ = -1;
        ImVec2      pick_at_{0.0f, 0.0f};   // in scene units
        std::string error_;
    };
}

#endif
