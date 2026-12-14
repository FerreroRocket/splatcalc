/* Body of the "skip" raster variants. raster.c includes it several times,
 * with RASTER_SKIP_NAME / RASTER_SKIP_ATTR set, and RASTER_SKIP_BLOCKS 0 or 1
 * (8-pixel finished-block mask on top of the per-row live range).
 * Everything here must inline: the RAM copy may not call flash code. */

RASTER_SKIP_ATTR void RASTER_SKIP_NAME(uint16_t *px, int y0, int h) {
  const int y1 = y0 + h, rw = render_w;
  int rows_alive = h;
  for (int r = 0; r < h; r++) {
    rows[r].live = (uint32_t)(rw - 1) << 16; /* lo = 0, hi = rw - 1 */
    rows[r].blocks = 0;
  }
  uint32_t overlaps = 0, evaluated = 0, saturated = 0, contribs = 0;

  for (uint32_t n = 0; n < render_table_len && rows_alive > 0; n++) {
    const vis_t *e = &render_table[render_order[n]];
    float uq, vq;
    int rx0, rx1, ry0, ry1;
    if (!entry_box(e, y0, y1, &uq, &vq, &rx0, &rx1, &ry0, &ry1)) continue;
    overlaps++;
    const float ca = bf16_decode(e->conic[0]), cb = bf16_decode(e->conic[1]),
                cc = bf16_decode(e->conic[2]);
    const float inv_a = ca > 0.0f ? 1.0f / ca : 0.0f;
    const unsigned icut = EXP_CUT[e->opacity], op = e->opacity;
    const float dcut = (float)icut * (9.0f / EXP_LUT_SIZE);
    const int32_t ddD = (int32_t)(2.0f * ca * D_SCALE);
    const int sr = e->rgb565 >> 11, sg = (e->rgb565 >> 5) & 63, sb = e->rgb565 & 31;

    for (int py = ry0; py < ry1; py++) {
      const int ri = py - y0;
      int lo = (int)(rows[ri].live & 0xFFFFu), hi = (int)(rows[ri].live >> 16);
      if (lo > hi) continue;                       /* row finished */
      const float dy = (float)py + 0.5f - vq;
      int xs, xe;
      if (!row_span(uq, dy, ca, cb, cc, inv_a, dcut, imax(rx0, lo), imin(rx1, hi + 1), &xs, &xe))
        continue;
      evaluated += (uint32_t)(xe - xs);
#if RASTER_SKIP_BLOCKS
      uint64_t *blk = &rows[ri].blocks;
#endif
      const float dx0 = (float)xs + 0.5f - uq;
      int32_t D = (int32_t)((ca * dx0 * dx0 + 2.0f * cb * dx0 * dy + cc * dy * dy) * D_SCALE);
      int32_t dD = (int32_t)((ca * (2.0f * dx0 + 1.0f) + 2.0f * cb * dy) * D_SCALE);
      uint16_t *row = px + ri * rw;
      uint8_t *trow = render_tbuf + ri * rw;
      int newly_done = 0;
      for (int x = xs; x < xe; x++, D += dD, dD += ddD) {
        const unsigned t8 = trow[x];
        if (t8 <= T_STOP) {
#if RASTER_SKIP_BLOCKS
          if ((*blk >> (x >> 3)) & 1u) {
            /* Finished block: jump to its end, advancing D and dD in closed
             * form: D(x+j) = D + j dD + j(j-1)/2 ddD. */
            const int k = imin((x | 7) + 1, xe) - x;
            evaluated -= (uint32_t)(k - 1);
            /* The loop increment adds one more step, so go k - 1 here. */
            D += (k - 1) * dD + ((k - 1) * (k - 2) / 2) * ddD;
            dD += (k - 1) * ddD;
            x += k - 1;
            continue;
          }
#endif
          saturated++;
          continue;
        }
        const unsigned i = D > 0 ? (unsigned)D >> D_FRAC_BITS : 0u;
        if (i >= icut) continue;
        contribs++;
        const unsigned tn = pixel_fixed(&row[x], t8, i, op, sr, sg, sb);
        trow[x] = (uint8_t)tn;
        if (tn <= T_STOP) {
          newly_done = 1;
#if RASTER_SKIP_BLOCKS
          const int b0 = x & ~7;
          if (b0 + 8 <= rw) {
            int all = 1;
            for (int j = 0; j < 8; j++) all &= trow[b0 + j] <= T_STOP;
            if (all) *blk |= (uint64_t)1u << (x >> 3);
          }
#endif
        }
      }
      if (newly_done) {
        while (lo <= hi && trow[lo] <= T_STOP) lo++;
        while (hi >= lo && trow[hi] <= T_STOP) hi--;
        if (lo > hi) {
          lo = 1;
          hi = 0;
          rows_alive--;
        }
        rows[ri].live = (uint32_t)lo | ((uint32_t)hi << 16);
      }
    }
  }
  render_diag.overlaps += overlaps;
  render_diag.px_evaluated += evaluated;
  render_diag.px_saturated += saturated;
  render_diag.contribs += contribs;
}
