// SPDX-License-Identifier: MIT

/*
 * GCSF guest driver for a MusyX game that plays its songs and its effects on studios of their own, and whose sample file
 * doesn't fit in main memory, such as Geist. It's driver/musyx.c with MUSYX_UPLOAD, MUSYX_STUDIOS and
 * MUSYX_LEVEL_STREAMS defined. The driver activates the game's studios and feeds them into studio 0 as the game's set-up
 * does. It also plays the streams of the game's levels, and the drive's audio streams that a level's script plays.
 * driver/musyx.c describes it.
 *
 * Build with `driver/build.py musyx_studios` (clang), after any change to driver/musyx.c too. The result is committed
 * as src/rip/driver_musyx_studios_blob.h.
 */

#define MUSYX_UPLOAD 1
#define MUSYX_STUDIOS 1
#define MUSYX_LEVEL_STREAMS 1
#define MUSYX_DRIVE_STREAMS 1

#include "musyx.c"
