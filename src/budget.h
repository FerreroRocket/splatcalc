/* RAM budget for SplatCalc.
 *
 * The N0120 gives an app about 149 KB of RAM. We keep the total under
 * BUDGET_LIMIT (140 KB) to leave headroom. Every static buffer gets a line
 * here, and the file that defines it must static_assert that its sizeof
 * matches. The Makefile also checks the linked .data + .bss against
 * BUDGET_STATIC_LIMIT, so a buffer left out of this table still fails the build.
 *
 * No malloc and no heap: these are all the RAM we use.
 */
#ifndef SPLATCALC_BUDGET_H
#define SPLATCALC_BUDGET_H

#include <assert.h>

/* Screen and strip geometry. */
#define SCREEN_W     320
#define SCREEN_H     240
#define STRIP_H      40
#define STRIP_COUNT  (SCREEN_H / STRIP_H)

/* Renderer limits. The sort variant is chosen at build time with
 * SORT_RADIX=0 (insertion sort of the table in place, the default) or
 * SORT_RADIX=1 (LSD radix sort, 2 x 8 bits, over two u16 index arrays). */
#ifndef SORT_RADIX
#define SORT_RADIX 0
#endif
#define RENDER_ENTRY_BYTES 16
#if SORT_RADIX
#define RENDER_TABLE_MAX   4000 /* visible splats per frame; the rest are dropped */
#else
#define RENDER_TABLE_MAX   5000
#endif

/* ---- Budget table (bytes) ------------------------------------------- */
/* name                    size                                 owner                          */
#define BUDGET_STRIP_BUF   (SCREEN_W * STRIP_H * 2)             /* strip.c: RGB565 strip, 25600 */
#define BUDGET_SPLAT_TABLE (RENDER_TABLE_MAX * RENDER_ENTRY_BYTES) /* render.c: visible table, 80000 */
#define BUDGET_TRANSMIT    (SCREEN_W * STRIP_H)                 /* render.c: u8 T per strip px, 12800 */
#if SORT_RADIX
#define BUDGET_SORT_INDEX  (2 * RENDER_TABLE_MAX * 2)           /* render.c: 2 x u16 index, 16000 */
#else
#define BUDGET_SORT_INDEX  0                                    /* insertion sort works in place */
#endif
#define BUDGET_MISC        (2 * 1024)                           /* small statics, libc, app state */
#define BUDGET_STACK       (16 * 1024)                          /* reserve for the call stack     */

#define BUDGET_STATIC_TOTAL (BUDGET_STRIP_BUF + BUDGET_SPLAT_TABLE + BUDGET_TRANSMIT + \
                             BUDGET_SORT_INDEX + BUDGET_MISC)
#define BUDGET_TOTAL        (BUDGET_STATIC_TOTAL + BUDGET_STACK)

#define BUDGET_LIMIT        (140 * 1024)
/* Most .data + .bss the linker may produce (checked by the Makefile). */
#define BUDGET_STATIC_LIMIT (BUDGET_LIMIT - BUDGET_STACK)

static_assert(BUDGET_TOTAL < BUDGET_LIMIT, "RAM budget exceeds 140 KB");
#if SORT_RADIX
static_assert(BUDGET_SPLAT_TABLE == 64000 && BUDGET_SORT_INDEX == 16000,
              "radix variant: 64 KB table + 2 x 8 KB index arrays");
static_assert(RENDER_TABLE_MAX <= 65535, "radix indices are u16");
#else
static_assert(BUDGET_SPLAT_TABLE == 80000, "insertion variant: 80 KB table");
#endif
static_assert(SCREEN_H % STRIP_H == 0, "strip height must divide screen height");

#endif
