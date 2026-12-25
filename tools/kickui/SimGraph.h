#ifndef KICKCAT_TOOLS_KICKUI_SIM_GRAPH_H
#define KICKCAT_TOOLS_KICKUI_SIM_GRAPH_H

#include <string>

#include "imgui.h"

#include "Simulator.h"

namespace kickcat::kickui
{
    // The simulated bus as a node graph. Drag a slave to move it; drop its entry port on a
    // port to plug it there. On a port already in use it goes in front of the slave there,
    // which moves behind it. Ports face like the bus topology: 0 top, 1 bottom, 2 left, 3 right.
    class SimGraph
    {
    public:
        // True when the wiring or a position changed this frame.
        bool render(SimScene& scene, bool editable, bool expert);

        // Forget a refused re-plug's message, e.g. when another scene is loaded.
        void clearMessage() { error_.clear(); }

    private:
        struct Target
        {
            int parent = -2;   // -1 = the master, -2 = none
            int port   = -1;
            int insert = -1;   // slave moving behind the dragged one, -1 = the port is free
            int spare  = -1;   // dragged slave's port that takes it
        };

        void layout(SimScene& scene);
        Target findTarget(SimScene const& scene, int dragged, ImVec2 entry, ImVec2 origin) const;
        bool apply(SimScene& scene, int dragged, Target const& target);
        bool setEntryPort(SimScene& scene, int node, int port);
        std::string hint(bool editable) const;

        int         pressed_  = -1;   // pressed, not dragged yet: a click alone never re-plugs
        int         dragging_ = -1;
        ImVec2      grab_{0.0f, 0.0f};
        Target      target_;
        std::string error_;
    };
}

#endif
