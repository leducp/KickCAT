#include <kickos/sys.h>

#include "kickcat/debug.h"
#include "kickcat/OS/Timer.h"

namespace kickcat
{
    std::error_code Timer::wait_next_tick()
    {
        kos_sleep_until(kos_monotonic_t{next_deadline_.count()});
        last_wakeup_ = now();

        next_deadline_ += period_;

        std::error_code ret{};
        last_overran_ = false;
        if (next_deadline_ < last_wakeup_)
        {
            dc_error("!!! LATE !!!\n");
            ret = std::error_code{ETIME, std::system_category()};
            last_overran_ = true;
        }
        while (next_deadline_ < last_wakeup_)
        {
            // We are late: compute a new deadline that keeps the cycle.
            next_deadline_ += period_;
        }

        return ret;
    }
}
