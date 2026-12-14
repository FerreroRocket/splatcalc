/* 5x7 bitmap font drawn into strips. It clips to the strip's rows and the
 * screen width, so text can cross strip boundaries.
 * Characters covered: space, digits, A-Z (lowercase prints as uppercase),
 * and : . - /
 */
#ifndef SPLATCALC_FONT_H
#define SPLATCALC_FONT_H

#include <stdint.h>

#define FONT_GLYPH_W   5
#define FONT_GLYPH_H   7
#define FONT_ADVANCE   6 /* glyph plus 1 column of spacing */

int font_text_width(const char *text, int scale);

void font_draw_text(uint16_t *px, int y0, int height,
                    int x, int y, int scale, uint16_t color, const char *text);

#endif
