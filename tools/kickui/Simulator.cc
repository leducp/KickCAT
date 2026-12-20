#include "Simulator.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <fstream>
#include <sstream>

#ifdef __linux__
#include <climits>
#include <csignal>
#include <cstring>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

#include "kickcat/OS/SharedMemory.h"
#endif

namespace kickcat::kickui
{
    namespace
    {
        // EtherCAT processing order of the ports around an ESC (ETG.1000-4).
        constexpr int PORT_ORDER[4] = {0, 3, 1, 2};
        // Ports handed out to children without an explicit port, after the entry port.
        constexpr int FREE_PORT_ORDER[4] = {1, 3, 2, 0};

        int indexInOrder(int port)
        {
            for (int i = 0; i < 4; ++i)
            {
                if (PORT_ORDER[i] == port)
                {
                    return i;
                }
            }
            return 0;
        }
    }

    std::vector<int> SimScene::assignedPorts() const
    {
        int const n = static_cast<int>(slaves.size());
        std::vector<int> ports(n, -1);
        std::vector<std::array<bool, 4>> used(n, {false, false, false, false});
        for (int i = 0; i < n; ++i)
        {
            int const entry = slaves[i].entry_port;
            if ((entry >= 0) and (entry < 4))
            {
                used[i][entry] = true;
            }
        }
        for (int i = 0; i < n; ++i)
        {
            int const p = slaves[i].parent;
            int const port = slaves[i].parent_port;
            if ((p >= 0) and (p < n) and (port >= 0) and (port < 4) and not used[p][port])
            {
                ports[i] = port;
                used[p][port] = true;
            }
        }
        for (int i = 0; i < n; ++i)
        {
            int const p = slaves[i].parent;
            if ((p < 0) or (p >= n) or (ports[i] >= 0))
            {
                continue;
            }
            for (int port : FREE_PORT_ORDER)
            {
                if (not used[p][port])
                {
                    ports[i] = port;
                    used[p][port] = true;
                    break;
                }
            }
        }
        return ports;
    }

    bool SimScene::isInBranch(int node, int ancestor) const
    {
        int const n = static_cast<int>(slaves.size());
        int steps = 0;
        while ((node >= 0) and (node < n) and (steps <= n))
        {
            if (node == ancestor)
            {
                return true;
            }
            node = slaves[node].parent;
            ++steps;
        }
        return false;
    }

    void SimScene::freezePorts()
    {
        std::vector<int> const ports = assignedPorts();
        for (int i = 0; i < static_cast<int>(slaves.size()); ++i)
        {
            if ((slaves[i].parent >= 0) and (ports[i] >= 0))
            {
                slaves[i].parent_port = ports[i];
            }
        }
    }

    int SimScene::freePort(int node) const
    {
        std::vector<int> const ports = assignedPorts();
        for (int port : FREE_PORT_ORDER)
        {
            bool used = (port == slaves[node].entry_port);
            for (int i = 0; i < static_cast<int>(slaves.size()); ++i)
            {
                if ((slaves[i].parent == node) and (ports[i] == port))
                {
                    used = true;
                }
            }
            if (redundancy and (node == static_cast<int>(slaves.size()) - 1) and (port == 1))
            {
                used = true;   // the redundant master closes the ring there
            }
            if (not used)
            {
                return port;
            }
        }
        return -1;
    }

    std::string SimScene::validate() const
    {
        int const n = static_cast<int>(slaves.size());
        for (int i = 0; i < n; ++i)
        {
            if ((slaves[i].entry_port < 0) or (slaves[i].entry_port > 3))
            {
                return "S" + std::to_string(i) + " is entered through port " + std::to_string(slaves[i].entry_port)
                     + ", which does not exist (0 to 3)";
            }
            if ((slaves[i].parent_port < -1) or (slaves[i].parent_port > 3))
            {
                return "S" + std::to_string(i) + " hangs off port " + std::to_string(slaves[i].parent_port)
                     + ", which does not exist (0 to 3)";
            }
        }
        int roots = 0;
        for (int i = 0; i < n; ++i)
        {
            int const p = slaves[i].parent;
            if (p < 0)
            {
                ++roots;
                continue;
            }
            if (p >= n)
            {
                return "S" + std::to_string(i) + " is plugged into S" + std::to_string(p) + ", which does not exist";
            }
            if (isInBranch(p, i))
            {
                return "S" + std::to_string(i) + " is plugged into its own branch: the wiring loops";
            }
        }
        if (roots != 1)
        {
            return "exactly one slave must be plugged into the master";
        }
        // An explicit port is a promise: two cables on one port, or a cable on the parent's
        // entry port, is an error, never silently moved elsewhere.
        for (int node = 0; node < n; ++node)
        {
            std::array<int, 4> taken{-1, -1, -1, -1};
            taken[slaves[node].entry_port] = node;
            for (int i = 0; i < n; ++i)
            {
                int const port = slaves[i].parent_port;
                if ((slaves[i].parent != node) or (port < 0))
                {
                    continue;
                }
                if (taken[port] >= 0)
                {
                    return "S" + std::to_string(node) + " port " + std::to_string(port) + " is used twice";
                }
                taken[port] = i;
            }
        }
        std::vector<int> const ports = assignedPorts();
        for (int i = 0; i < n; ++i)
        {
            if ((slaves[i].parent >= 0) and (ports[i] < 0))
            {
                return "S" + std::to_string(slaves[i].parent) + " has no free port left for S" + std::to_string(i);
            }
        }
        if (redundancy)
        {
            int const tail = n - 1;
            bool used = (slaves[tail].entry_port == 1);
            for (int i = 0; i < n; ++i)
            {
                if ((slaves[i].parent == tail) and (ports[i] == 1))
                {
                    used = true;
                }
            }
            if (used)
            {
                return "cable redundancy closes the ring on S" + std::to_string(tail)
                     + " port 1, which is in use: free it or turn redundancy off";
            }
        }
        return {};
    }

    bool SimScene::save(char const* path, std::string& message) const
    {
        std::string const invalid = validate();
        if (not invalid.empty())
        {
            message = std::string("not saved, ") + path + ": " + invalid;
            return false;
        }
        std::ofstream f(path);
        if (not f) { message = std::string("cannot write ") + path; return false; }
        int red = 0;
        if (redundancy) { red = 1; }
        f << "# kickui sim scene\n";
        f << "redundancy " << red << "\n";
        for (SimSlave const& s : slaves)
        {
            f << "slave " << s.config << " " << s.parent << " " << s.parent_port << " " << s.entry_port
              << " " << s.x << " " << s.y << "\n";
        }
        if (not f)
        {
            message = std::string("write error on ") + path;
            return false;
        }
        message = std::string("saved ") + path;
        return true;
    }

    bool SimScene::load(char const* path, std::string& message)
    {
        std::ifstream f(path);
        if (not f) { message = std::string("cannot open ") + path; return false; }
        std::vector<SimSlave> loaded;
        bool red = false;
        std::string tok;
        while (f >> tok)
        {
            if (tok == "redundancy")
            {
                int v = 0;
                f >> v;
                red = (v != 0);
            }
            else if (tok == "slave")
            {
                // "slave <config> <parent> [<parent port> <entry port> <x> <y>]": older scenes stop at the parent.
                SimSlave s;
                std::string cfg;
                std::string rest;
                f >> cfg;
                std::getline(f, rest);
                std::istringstream fields(rest);
                fields >> s.parent;
                int parent_port = -1;
                int entry_port  = 0;
                float x = -1.0f;
                float y = -1.0f;
                int extra = 0;
                if (fields >> parent_port)
                {
                    extra += 1;
                    if (fields >> entry_port)
                    {
                        extra += 1;
                        if (fields >> x)
                        {
                            extra += 1;
                            if (fields >> y)
                            {
                                extra += 1;
                            }
                        }
                    }
                }
                if ((extra != 0) and (extra != 4))
                {
                    message = std::string("not loaded, ") + path + ": incomplete record for " + cfg;
                    return false;
                }
                if (extra == 4)
                {
                    s.parent_port = parent_port;
                    s.entry_port  = entry_port;
                    s.x = x;
                    s.y = y;
                }
                std::snprintf(s.config, sizeof(s.config), "%s", cfg.c_str());
                loaded.push_back(s);
            }
            else
            {
                std::string rest;   // comment / unknown: skip the line
                std::getline(f, rest);
            }
        }
        if (loaded.empty()) { message = std::string("no slaves in ") + path; return false; }
        SimScene candidate;
        candidate.slaves     = std::move(loaded);
        candidate.redundancy = red;
        std::string invalid = candidate.validate();
        if (not invalid.empty())
        {
            message = std::string("not loaded, ") + path + ": " + invalid;
            return false;
        }
        candidate.freezePorts();
        slaves     = std::move(candidate.slaves);
        redundancy = red;
        message    = std::string("loaded ") + path;
        return true;
    }

    bool SimScene::writeTopologyFile(std::string const& path, std::string& error) const
    {
        // Each child needs a DISTINCT port on its parent: two children sharing a
        // port would overwrite each other in EmulatedNetwork::connect() and
        // silently orphan a slave.
        error = validate();
        if (not error.empty())
        {
            return false;
        }
        int root_index = 0;
        for (int i = 0; i < static_cast<int>(slaves.size()); ++i)
        {
            if (slaves[i].parent < 0)
            {
                root_index = i;
            }
        }
        std::vector<int> ports = assignedPorts();

        std::string json = "{\n";
        json += "  \"injection\": {\"node\": " + std::to_string(root_index) + ", \"port\": "
              + std::to_string(slaves[root_index].entry_port) + "},\n";
        json += "  \"links\": [\n";
        bool first = true;
        for (int i = 0; i < static_cast<int>(slaves.size()); ++i)
        {
            SimSlave const& s = slaves[i];
            if (s.parent < 0) { continue; }
            if (not first) { json += ",\n"; }
            first = false;
            json += "    {\"a\": " + std::to_string(s.parent) +
                    ", \"port_a\": " + std::to_string(ports[i]) +
                    ", \"b\": " + std::to_string(i) + ", \"port_b\": " + std::to_string(s.entry_port) + "}";
        }
        json += "\n  ]";
        if (redundancy)
        {
            // The redundant master port closes the ring on the tail slave's
            // spare port (port 1, the downstream side of the last slave).
            int tail = static_cast<int>(slaves.size()) - 1;
            json += ",\n  \"redundancy_injection\": {\"node\": " + std::to_string(tail) + ", \"port\": 1}";
        }
        json += "\n}\n";

        std::ofstream out(path);
        if (not out.is_open())
        {
            error = "cannot write topology file " + path;
            return false;
        }
        out << json;
        if (not out)
        {
            error = "write error on topology file " + path;
            return false;
        }
        return true;
    }

    namespace
    {
        // The frame's walk through the configured tree: a node is scanned (gets its
        // auto-increment position) when the frame passes its port 0, which for a node
        // entered on another port is on the way back from its port-0 branch.
        // Returns true once the frame left the segment through the redundant master port.
        bool walkScan(int node, std::vector<SimSlave> const& slaves, std::vector<int> const& ports,
                      int redundancy_tail, std::vector<int>& order)
        {
            int const entry = slaves[node].entry_port;
            if (entry == 0)
            {
                order.push_back(node);
            }
            int const start = indexInOrder(entry);
            for (int k = 1; k < 4; ++k)
            {
                int const port = PORT_ORDER[(start + k) % 4];
                if ((node == redundancy_tail) and (port == 1))
                {
                    return true;
                }
                int child = -1;
                for (int i = 0; i < static_cast<int>(slaves.size()); ++i)
                {
                    if ((slaves[i].parent == node) and (ports[i] == port))
                    {
                        child = i;
                    }
                }
                if ((child >= 0) and walkScan(child, slaves, ports, redundancy_tail, order))
                {
                    return true;
                }
                if (port == 0)
                {
                    order.push_back(node);   // through the processing unit: on return, or looped back
                }
            }
            return false;
        }
    }

    std::vector<int> SimScene::scanToEditorOrder() const
    {
        if (not validate().empty())
        {
            return {};
        }
        int root = 0;
        for (int i = 0; i < static_cast<int>(slaves.size()); ++i)
        {
            if (slaves[i].parent < 0)
            {
                root = i;
            }
        }
        int redundancy_tail = -1;
        if (redundancy)
        {
            redundancy_tail = static_cast<int>(slaves.size()) - 1;
        }
        std::vector<int> order;
        walkScan(root, slaves, assignedPorts(), redundancy_tail, order);
        if (order.size() != slaves.size())
        {
            return {};
        }
        return order;
    }

#ifdef __linux__
    // Resolve the network_simulator binary next to this executable
    // (build/<...>/simulation/network_simulator vs .../tools/kickui/kickui).
    std::string SimulatorProcess::simulatorPath() const
    {
        char buf[PATH_MAX];
        ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
        if (n <= 0) { return "network_simulator"; }
        buf[n] = '\0';
        std::string exe = buf;
        std::string dir = exe.substr(0, exe.find_last_of('/'));
        return dir + "/../../simulation/network_simulator";
    }

    bool SimulatorProcess::launch(SimScene const& scene, std::string& error)
    {
        if (pid_ > 0) { return true; }
        if (scene.slaves.empty())
        {
            error = "no slaves configured";
            return false;
        }

        // Per-PID path so concurrent KickUI instances don't clobber each other.
        topo_path_ = "/tmp/kickui_topology_" + std::to_string(getpid()) + ".json";
        if (not scene.writeTopologyFile(topo_path_, error)) { return false; }

        // Stale tap shm from a crashed sim desyncs the frame stream -> connect fails on WKC.
        ::unlink("/dev/shm/tap_nominal");
        ::unlink("/dev/shm/tap_redundant");

        // Control bus, created + stamped before the fork so the child can attach.
        control_shm_ = "/kickui_ctrl_" + std::to_string(getpid());
        control_ = std::make_unique<sim::SimulatorControlClient>();
        try
        {
            control_->open(control_shm_);
        }
        catch (std::exception const& e)
        {
            error = std::string("control channel: ") + e.what();
            releaseControl();               // drop the (possibly half-created) segment
            ::unlink(topo_path_.c_str());   // topology file was written just above
            topo_path_.clear();
            return false;
        }

        std::string bin = simulatorPath();
        // network_simulator -i tap:server [-r tap:server] --control <shm> --topology <file> -s <cfg0> ...
        // --topology / -s come last; -s consumes the remaining arguments.
        std::vector<std::string> args = {bin, "-i", "tap:server"};
        if (scene.redundancy)
        {
            args.push_back("-r");
            args.push_back("tap:server");   // redundant pair uses the default tap_redundant shm
        }
        args.push_back("--control");
        args.push_back(control_shm_);
        args.push_back("--topology");
        args.push_back(topo_path_);
        args.push_back("-s");
        for (auto const& s : scene.slaves) { args.push_back(s.config); }
        std::vector<char*> argv;
        argv.reserve(args.size() + 1);
        for (auto& a : args) { argv.push_back(a.data()); }
        argv.push_back(nullptr);

        pid_t pid = fork();
        if (pid < 0)
        {
            releaseControl();
            ::unlink(topo_path_.c_str());
            topo_path_.clear();
            error = "fork failed";
            return false;
        }
        if (pid == 0)
        {
            // Die with the GUI even on an abnormal exit (Ctrl-C, kill, crash)
            // that never runs the destructors. Re-check the parent didn't
            // already exit between fork and here, else we'd miss the signal.
            prctl(PR_SET_PDEATHSIG, SIGTERM);
            if (getppid() == 1) { _exit(0); }
            execv(bin.c_str(), argv.data());
            _exit(127);  // exec failed
        }
        pid_ = pid;
        broken_links_.clear();
        return true;
    }

    void SimulatorProcess::stop()
    {
        if (pid_ <= 0) { return; }
        kill(pid_, SIGTERM);
        waitpid(pid_, nullptr, 0);
        pid_ = -1;
        releaseControl();
        if (not topo_path_.empty())
        {
            ::unlink(topo_path_.c_str());
            topo_path_.clear();   // match reap()'s postcondition
        }
    }

    bool SimulatorProcess::reap()
    {
        if (pid_ <= 0) { return false; }
        int status = 0;
        if (waitpid(pid_, &status, WNOHANG) == pid_)  // exited on its own
        {
            pid_ = -1;
            releaseControl();
            if (not topo_path_.empty())
            {
                ::unlink(topo_path_.c_str());
                topo_path_.clear();
            }
            return true;
        }
        return false;
    }

    void SimulatorProcess::releaseControl()
    {
        control_.reset();
        if (not control_shm_.empty())
        {
            SharedMemory::unlink(control_shm_);
            control_shm_.clear();
        }
    }

    bool SimulatorProcess::nextEvent(sim::ControlEvent& out)
    {
        if (not control_) { return false; }
        return control_->nextEvent(out);
    }

    void SimulatorProcess::setLinkBroken(int a, int b, bool broken)
    {
        if ((not control_) or (a < 0) or (b < 0) or (a == b)) { return; }
        if (broken)
        {
            control_->breakLink(static_cast<uint16_t>(a), static_cast<uint16_t>(b));
        }
        else
        {
            control_->healLink(static_cast<uint16_t>(a), static_cast<uint16_t>(b));
        }
        auto key = std::make_pair(std::min(a, b), std::max(a, b));
        if (broken) { broken_links_.insert(key); }
        else        { broken_links_.erase(key); }
    }

    void SimulatorProcess::setClockJitter(int node, int64_t amplitude_ns)
    {
        if ((not control_) or (node < 0) or (amplitude_ns < 0)) { return; }
        control_->setClockJitter(static_cast<uint16_t>(node), amplitude_ns);
    }
#endif
}
