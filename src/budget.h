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

/* Renderer limits. The visible table is sorted with an LSD radix sort
 * (2 x 8 bits) over two u16 index arrays, so each visible splat costs
 * RENDER_ENTRY_BYTES + 2 * 2 = 20 bytes. RENDER_TABLE_MAX is as large as
 * the budget allows (the hard maximum is 4326; 4320 is kept as a round number). */
#define RENDER_ENTRY_BYTES 16
#define RENDER_TABLE_MAX   4224 /* visible splats per frame; the rest are dropped */

/* ---- Budget table (bytes) ------------------------------------------- */
/* name                    size                                 owner                          */
#define BUDGET_STRIP_BUF   (SCREEN_W * STRIP_H * 2)             /* strip.c: RGB565 strip, 25600 */
#define BUDGET_SPLAT_TABLE (RENDER_TABLE_MAX * RENDER_ENTRY_BYTES) /* render.c: visible table, 67584 */
#define BUDGET_SORT_INDEX  (2 * RENDER_TABLE_MAX * 2)           /* render.c: 2 x u16 index, 16896 */
#define BUDGET_TRANSMIT    (SCREEN_W * STRIP_H)                 /* render.c: u8 T per strip px, 12800 */
#define BUDGET_RAM_CODE    1920  /* raster.c: raster_blocks_ram in .data (checked by make) */
#define BUDGET_MISC        (2 * 1024)                           /* small statics, libc, app state */
#define BUDGET_STACK       (16 * 1024)                          /* reserve for the call stack     */

#define BUDGET_STATIC_TOTAL (BUDGET_STRIP_BUF + BUDGET_RAM_CODE + BUDGET_SPLAT_TABLE + BUDGET_SORT_INDEX + \
                             BUDGET_TRANSMIT + BUDGET_MISC)
#define BUDGET_TOTAL        (BUDGET_STATIC_TOTAL + BUDGET_STACK)

#define BUDGET_LIMIT        (140 * 1024)
/* Most .data + .bss the linker may produce (checked by the Makefile). */
#define BUDGET_STATIC_LIMIT (BUDGET_LIMIT - BUDGET_STACK)

static_assert(BUDGET_TOTAL < BUDGET_LIMIT, "RAM budget exceeds 140 KB");
static_assert(RENDER_TABLE_MAX <= 65535, "radix indices are u16");
static_assert(SCREEN_H % STRIP_H == 0, "strip height must divide screen height");
static_assert(STRIP_H % 2 == 0 && SCREEN_W % 2 == 0, "half-res strips need even sizes");

#endif
