#include <cerrno>

#include <kickos/sys/errno.h>

#include "OS/KickOS/ErrorCode.h"

namespace kickcat
{
    int toErrno(int32_t rc)
    {
        if (rc >= 0)
        {
            return 0;
        }

        switch (-rc)
        {
            case KOS_EDEADLK:      { return EDEADLK;      }
            case KOS_ENOSYS:       { return ENOSYS;       }
            case KOS_EOVERFLOW:    { return EOVERFLOW;    }
            case KOS_EMSGSIZE:     { return EMSGSIZE;     }
            case KOS_ENOTSUP:      { return ENOTSUP;      }
            case KOS_ENETDOWN:     { return ENETDOWN;     }
            case KOS_ETIMEDOUT:    { return ETIMEDOUT;    }
            case KOS_ECONNREFUSED: { return ECONNREFUSED; }
            case KOS_EALREADY:     { return EALREADY;     }
            case KOS_ECANCELED:    { return ECANCELED;    }
            case KOS_EOWNERDEAD:   { return EOWNERDEAD;   }
            default:               { return -rc;          } // the first ones are the same everywhere
        }
    }
}
