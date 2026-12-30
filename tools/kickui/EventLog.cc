#include "EventLog.h"

#include <array>
#include <chrono>
#include <cstdio>
#include <ctime>

#include "Theme.h"

namespace kickcat::kickui
{
    std::string EventLog::nowHHMMSS()
    {
        std::time_t t = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
        std::tm tm{};
#ifdef _WIN32
        localtime_s(&tm, &t);
#else
        localtime_r(&t, &tm);
#endif
        char buf[16];
        std::snprintf(buf, sizeof(buf), "%02d:%02d:%02d", tm.tm_hour, tm.tm_min, tm.tm_sec);
        return buf;
    }

    void EventLog::add(Severity severity, std::string text)
    {
        entries_.push_back(Entry{nowHHMMSS(), std::move(text), severity});
        while (entries_.size() > 500)
        {
            entries_.pop_front();
            if (acked_ > 0) { --acked_; }
        }
    }

    size_t EventLog::unread() const
    {
        if (entries_.size() < acked_)
        {
            return 0;
        }
        return entries_.size() - acked_;
    }

    size_t EventLog::unreadAlerts() const
    {
        size_t count = 0;
        for (size_t i = acked_; i < entries_.size(); ++i)
        {
            if (entries_[i].severity != Severity::info)
            {
                count += 1;
            }
        }
        return count;
    }

    size_t EventLog::unreadErrors() const
    {
        size_t count = 0;
        for (size_t i = acked_; i < entries_.size(); ++i)
        {
            if (entries_[i].severity == Severity::error)
            {
                count += 1;
            }
        }
        return count;
    }

    void EventLog::clear()
    {
        entries_.clear();
        acked_ = 0;
    }

    void EventLog::update(std::shared_ptr<BusSnapshot const> const& snap, bool connected, bool bus_lost,
                          std::function<int(int)> const& slave_label)
    {
        if (not connected or (snap == nullptr))
        {
            have_prev_ = false;   // don't log stale deltas across (re)connect
            return;
        }
        int const n = static_cast<int>(snap->slaves.size());

        if (bus_lost and not prev_bus_lost_)
        {
            add(Severity::error, "Bus communication lost");
        }
        prev_bus_lost_ = bus_lost;

        bool red = snap->redundancy_active;
        if (red and not prev_redundancy_)     { add(Severity::warning, REDUNDANCY_ACTIVE_TEXT); }
        if (not red and prev_redundancy_)     { add(Severity::info, "Cable redundancy cleared: ring intact"); }
        prev_redundancy_ = red;

        if (have_prev_ and (static_cast<int>(prev_al_.size()) == n))
        {
            for (int i = 0; i < n; ++i)
            {
                uint8_t a = snap->slaves[i].al_status;
                if (a != prev_al_[i])
                {
                    char line[160];
                    Severity severity = Severity::info;
                    if (a & AL_ERROR_BIT)
                    {
                        severity = Severity::error;
                        std::snprintf(line, sizeof(line), "S%d  %s -> %s+ERR  (0x%04X %s)",
                                      slave_label(i), stateLabel(prev_al_[i]), stateLabel(a),
                                      snap->slaves[i].stats.al_status_code,
                                      ALStatus_to_string(snap->slaves[i].stats.al_status_code));
                    }
                    else
                    {
                        std::snprintf(line, sizeof(line), "S%d  %s -> %s",
                                      slave_label(i), stateLabel(prev_al_[i]), stateLabel(a));
                    }
                    add(severity, line);
                }
                for (int p = 0; p < 4; ++p)
                {
                    uint64_t lost = snap->slaves[i].stats.lost_total[p];
                    if ((i < static_cast<int>(prev_lost_.size())) and (lost > prev_lost_[i][p]))
                    {
                        char line[96];
                        std::snprintf(line, sizeof(line), "S%d  port %d: link lost (total %llu)",
                                      slave_label(i), p, static_cast<unsigned long long>(lost));
                        add(Severity::warning, line);
                    }
                }
            }
        }

        prev_al_.resize(n);
        prev_lost_.resize(n);
        for (int i = 0; i < n; ++i)
        {
            prev_al_[i] = snap->slaves[i].al_status;
            for (int p = 0; p < 4; ++p) { prev_lost_[i][p] = snap->slaves[i].stats.lost_total[p]; }
        }
        have_prev_ = true;
    }
}
