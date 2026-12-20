// portdefs.h pour ScummVM compile avec KallistiOS (NONSTANDARD_PORT) : inclus par common/scummsys.h
#ifndef EMI_DC_PORTDEFS_H
#define EMI_DC_PORTDEFS_H

#include <sys/types.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <assert.h>
#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <math.h>
#include <time.h>
#include <new>
#include <limits>

// newlib : ctype.h definit _X, qui sert de nom de variable dans ScummVM
#undef _X
#undef _N
#undef _B
#undef _C
#undef _L
#undef _P
#undef _S
#undef _U

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#endif
