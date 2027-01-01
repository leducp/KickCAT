#include <kickos/kos.h>

#include "OS/Time.h"

namespace kickcat
{
    nanoseconds now()
    {
        return nanoseconds{kos_monotonic_now().ns};
    }

    nanoseconds since_unix_epoch()
    {
        return duration_cast<nanoseconds>(system_clock::now().time_since_epoch());
    }

    void sleep(nanoseconds ns)
    {
        kos::sleep_for(ns);
    }
}
