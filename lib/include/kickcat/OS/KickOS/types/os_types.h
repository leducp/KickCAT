#ifndef KICKCAT_OS_KICKOS_OS_TYPES_H
#define KICKCAT_OS_KICKOS_OS_TYPES_H

#include <kickos/sys.h>

namespace kickcat
{
    using os_mutex  = kos_mutex_t;
    using os_cond   = kos_cond_t;
    using os_sem    = kos_sem_t;
    using os_shm    = struct kos_window;
    using os_thread = kos_thread_t;
    using os_pid    = kos_task_t;

    constexpr auto thread_self = kos_thread_self;
}

#endif
