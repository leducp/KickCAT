#ifndef KICKCAT_TYPES_H
#define KICKCAT_TYPES_H

// KICKOS first: a simulated KickOS board may be built by a compiler that defines __unix__
#if defined(KICKOS)
#include "OS/KickOS/types/os_types.h"
#elif defined(__unix__) || defined(__NuttX__)
#include "OS/Unix/types/os_types.h"
#elif defined(__MINGW64__ ) || defined(_MSC_VER)
#include "OS/Windows/types/os_types.h"
#elif __PikeOS__
#include "OS/PikeOS/types/os_types.h"
#endif

#endif
