// SPDX-License-Identifier: MIT

/*
 * GCSF guest driver for a MusyX game that plays its songs and its effects on studios of their own, and whose sample file
 * doesn't fit in main memory, such as Geist. It's driver/musyx.c with MUSYX_UPLOAD and MUSYX_STUDIOS defined. The driver
 * activates the game's studios and feeds them into studio 0 as the game's set-up does. driver/musyx.c describes it.
 *
 * Build with `driver/build.py musyx_studios` (clang), after any change to driver/musyx.c too. The result is committed
 * as src/rip/driver_musyx_studios_blob.h.
 */

#define MUSYX_UPLOAD 1
#define MUSYX_STUDIOS 1

#include "musyx.c"
