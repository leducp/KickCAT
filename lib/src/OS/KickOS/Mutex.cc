#include "Error.h"
#include "OS/KickOS/ErrorCode.h"
#include "OS/Mutex.h"

namespace kickcat
{
    Mutex::Mutex(os_mutex* mutex)
        : pmutex_(mutex)
        , mutex_(KOS_MUTEX_INIT)
    {
        if (mutex == nullptr)
        {
            pmutex_ = &mutex_;
        }
    }


    Mutex::~Mutex() = default;


    void Mutex::init()
    {
        *pmutex_ = KOS_MUTEX_INIT;
    }


    void Mutex::lock()
    {
        // As std::mutex: when the holder died, every lock() throws EOWNERDEAD until the next init()
        int rc = kickos_mutex_take(pmutex_, KOS_NEVER.ns, KOS_LIMIT_MONOTONIC);
        if (rc < 0)
        {
            THROW_KICKOS_ERROR("kickos_mutex_take()", rc);
        }
    }


    void Mutex::unlock()
    {
        int rc = kos_mutex_unlock(pmutex_);
        if (rc < 0)
        {
            THROW_KICKOS_ERROR("kos_mutex_unlock()", rc);
        }
    }


    bool Mutex::tryLock()
    {
        int rc = kickos_mutex_take(pmutex_, KOS_POLL.ns, KOS_LIMIT_MONOTONIC);
        if (rc < 0)
        {
            // EDEADLK: the caller already holds it
            if ((rc == -KOS_EBUSY) or (rc == -KOS_EDEADLK))
            {
                return false;
            }
            THROW_KICKOS_ERROR("kickos_mutex_take()", rc);
        }

        return true;
    }


    LockGuard::LockGuard(Mutex& mutex)
        : mutex_(mutex)
    {
        mutex_.lock();
    }


    LockGuard::~LockGuard()
    {
        mutex_.unlock();
    }


    TryLockGuard::TryLockGuard(Mutex& mutex)
        : mutex_(mutex)
        , owned_(mutex.tryLock())
    {
    }


    TryLockGuard::~TryLockGuard()
    {
        if (owned_)
        {
            mutex_.unlock();
        }
    }
}
