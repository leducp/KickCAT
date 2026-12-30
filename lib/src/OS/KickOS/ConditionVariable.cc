#include <kickos/kos.h>
#include <kickos/sys/errno.h>

#include "Error.h"
#include "OS/ConditionVariable.h"
#include "OS/KickOS/ErrorCode.h"

namespace kickcat
{
    ConditionVariable::ConditionVariable(os_cond* cond)
        : pcond_(cond)
        , cond_(KOS_COND_INIT)
    {
        if (cond == nullptr)
        {
            pcond_ = &cond_;
        }
    }


    ConditionVariable::~ConditionVariable() = default;


    void ConditionVariable::init()
    {
        *pcond_ = KOS_COND_INIT;
    }


    void ConditionVariable::wait(Mutex& mutex, std::function<bool(void)> stopWaiting)
    {
        while (not stopWaiting())
        {
            int rc = kos_cond_wait(pcond_, mutex.pmutex_, KOS_NEVER);
            if (rc < 0)
            {
                THROW_KICKOS_ERROR("kos_cond_wait()", rc);
            }
        }
    }


    int ConditionVariable::wait_until(Mutex& mutex, nanoseconds timeout, std::function<bool(void)> stopWaiting)
    {
        kos_monotonic_t const deadline = kos::after(timeout);

        while (not stopWaiting())
        {
            int rc = kos_cond_wait(pcond_, mutex.pmutex_, deadline);
            if (rc < 0)
            {
                return toErrno(rc);
            }
        }

        return 0;
    }


    void ConditionVariable::signal()
    {
        int rc = kos_cond_signal(pcond_);
        if (rc < 0)
        {
            THROW_KICKOS_ERROR("kos_cond_signal()", rc);
        }
    }
}
