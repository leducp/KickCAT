#ifndef KICKCAT_TOOLS_KICKUI_SIMULATOR_H
#define KICKCAT_TOOLS_KICKUI_SIMULATOR_H

#include <functional>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "kickcat/SimulatorControl.h"

namespace kickcat::kickui
{
    // One slave of the simulated bus: its config file and how it is wired. The tree
    // must stay acyclic; validate() says why when it is not.
    struct SimSlave
    {
        char  config[256] = "simulation/slave_configs/ecat402-drive.json";
        static constexpr int MASTER    = -1;
        static constexpr int UNPLUGGED = -2;
        static constexpr int RED       = -3;   // the redundant port of the master, never a parent

        int   parent      = MASTER; // slave it is plugged into, or one of the above
        int   parent_port = -1;   // port of the parent it hangs off; -1 = the next free one
        int   entry_port  = 0;    // its port the cable from the parent enters: 0 (IN) on a normal bus
        float x           = -1.0f;  // editor position, unscaled; negative = laid out automatically
        float y           = -1.0f;
    };

    // Where a cable goes: a port of a slave, or MASTER or RED with port 0.
    struct SimPort
    {
        int node = SimSlave::UNPLUGGED;
        int port = 0;
        bool operator==(SimPort const& other) const { return (node == other.node) and (port == other.port); }
    };

    // The running simulator, for the views that break its cables (all optional: inactive without one).
    struct SimHooks
    {
        bool running = false;
        std::set<std::pair<int, int>> const* broken_links = nullptr;   // sim S# pairs (a<b)
        std::function<void(int, int, bool)>  set_link_broken;          // sim S# pair -> break/heal
    };

    // The simulator editor scene: slaves and ring cable, scene persistence, the
    // network_simulator topology file, and the editor<->scan order mapping.
    class SimScene
    {
    public:
        std::vector<SimSlave> slaves{SimSlave{}};
        // Slave and port the redundant master port is plugged into: the ring. No slave = no redundancy.
        int  ring_slave = -1;
        int  ring_port  = 1;
        bool redundant() const { return ring_slave >= 0; }

        // Per-slave port on its parent: the explicit one, else the next free one in
        // processing order. -1 for a root, or when the parent has no port left.
        std::vector<int> assignedPorts() const;

        // Empty when the wiring makes sense, else why not. A slave may still be unplugged.
        std::string validate() const;
        // Empty when it can also be simulated: every slave reached from the master.
        std::string launchable() const;

        // Take the slave out. The ones plugged into it are left unplugged.
        void remove(int node);
        // Put a cable between two ports, in place of the ones they have. Each slave then hangs off the side that
        // leads to the master. False, and nothing changes, when the slaves would form a loop.
        bool connect(SimPort a, SimPort b);
        // Port in use: the slave's entry, a child, or the ring.
        bool portUsed(int node, int port) const;

        // Write down the port every slave hangs off, so editing one slave never moves another's cable.
        void freezePorts();

        // The node's first port free for a new child (not its entry, not a child's), -1 if none.
        int freePort(int node) const;

        // True when 'node' sits in the branch below 'ancestor' (or is it).
        bool isInBranch(int node, int ancestor) const;

        // Save/load the editor scene as a small text file, so a topology is easy
        // to reproduce and share. Return false (and set message) on failure.
        bool save(char const* path, std::string& message) const;
        bool load(char const* path, std::string& message);

        // Serialize into a network_simulator --topology file: a master injection
        // point on the root + one connect() edge per non-root slave. False (and
        // sets error) if the tree is not a single segment.
        bool writeTopologyFile(std::string const& path, std::string& error) const;

        // scan position -> editor S#, from the configured tree (the master scans
        // in EtherCAT processing order, not add order). Empty if the editor is
        // not a single-rooted valid tree.
        std::vector<int> scanToEditorOrder() const;
    };

#ifdef __linux__
    // The network_simulator child process: launch/stop/reap plus the out-of-band
    // control bus used to break/heal links at runtime.
    class SimulatorProcess
    {
    public:
        ~SimulatorProcess() { stop(); }

        bool running() const { return pid_ > 0; }
        int  pid() const     { return pid_; }

        // Launch with the given scene (topology file path is per-PID). The caller
        // must have released any live session on the tap first.
        bool launch(SimScene const& scene, std::string& error);
        void stop();    // SIGTERM + waitpid; no-op when not running
        bool reap();    // true when the child exited on its own since the last call

        // Break/heal the wire between two SIM slave indices and remember it so
        // the link draws broken until healed. No-op without a running simulator.
        void setLinkBroken(int a, int b, bool broken);
        std::set<std::pair<int, int>> const& brokenLinks() const { return broken_links_; }

        // Inject zero-mean DC-clock jitter (ns amplitude) on a SIM slave index; 0 disables.
        // No-op without a running simulator.
        void setClockJitter(int node, int64_t amplitude_ns);

        // Pop one message from the simulator's return stream (acks + events).
        // False when nothing is pending (or when not running). The caller drains
        // in a loop each frame and dispatches on `out.type`.
        bool nextEvent(sim::ControlEvent& out);

    private:
        std::string simulatorPath() const;
        void releaseControl();   // tear down the client + unlink the segment

        int         pid_ = -1;
        std::string topo_path_;     // temp topology file, written on launch
        std::string control_shm_;   // control-bus segment name (per-PID)
        std::unique_ptr<sim::SimulatorControlClient> control_;   // created per launch
        std::set<std::pair<int, int>> broken_links_;   // sim-index pairs (a<b) currently broken
    };
#endif
}

#endif
