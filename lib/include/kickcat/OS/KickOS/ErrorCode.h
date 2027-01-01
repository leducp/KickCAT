#ifndef KICKCAT_KICKOS_ERROR_CODE_H
#define KICKCAT_KICKOS_ERROR_CODE_H

#include "kickcat/Error.h"

// A KickOS call answers the negated errno
#define THROW_KICKOS_ERROR(msg, rc)     THROW_SYSTEM_ERROR_CODE(msg, -(rc))

#endif
