#ifndef KICKCAT_KICKOS_ERROR_CODE_H
#define KICKCAT_KICKOS_ERROR_CODE_H

#include <cstdint>

#include "kickcat/Error.h"

namespace kickcat
{
    /// The numbers of KickOS (KOS_ETIMEDOUT) and of the C library (ETIMEDOUT) are not all the same
    /// \param  rc  what a KickOS call returned
    /// \return the errno code of a refusal, 0 for a success
    int toErrno(int32_t rc);

    #define THROW_KICKOS_ERROR(msg, rc)     THROW_SYSTEM_ERROR_CODE(msg, kickcat::toErrno(rc))
}

#endif
