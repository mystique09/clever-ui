/*
 * CleverUI Host SDK — TrueType Font Atlas & Glyph Text Engine (cui_atlas.c)
 *
 * Packs Segoe UI (sans) + Cascadia Mono (mono) with Arial/Consolas fallbacks
 * across 9 UI sizes into a single 1024x1024 R8 texture with 2x1 horizontal
 * oversampling, pre-baked ASCII kerning tables (18 KB/font, zero kept TTF
 * bytes after init), UTF-8 decoding, and crisp tofu fallback boxes.
 */

#define STB_TRUETYPE_IMPLEMENTATION
#include "cui_internal.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Baked UI font sizes (CSS/DirectWrite em-pixel sizing via STBTT_POINT_SIZE) */
static const float kBakedSizes[CUI_FONT_SIZE_COUNT] = {
  12.0f, 13.0f, 14.0f, 15.0f, 16.0f, 18.0f, 20.0f, 22.0f, 24.0f
};

/* Extra common UI Unicode glyphs baked alongside ASCII 32..126:
 * middle dot, multiplication, en-dash, em-dash, bullet, ellipsis, right arrow, checkmark */
static const int kExtraCodepoints[CUI_EXTRA_COUNT] = {
  0x00B7, 0x00D7, 0x2013, 0x2014, 0x2022, 0x2026, 0x2192, 0x2713
};

/* Temporary TTF buffer & parser state used ONLY during cui_atlas_init() */
typedef struct {
  uint8_t *ttf_data;
  stbtt_fontinfo info;
} TempFontData;

static bool load_temp_font(UiFont *font, TempFontData *tmp, const char *const *paths, size_t path_count) {
  memset(font, 0, sizeof(*font));
  memset(tmp, 0, sizeof(*tmp));
  for (size_t i = 0; i < path_count; i++) {
    size_t sz = 0;
    uint8_t *data = cui_read_entire_file(paths[i], &sz);
    if (data) {
      int offset = stbtt_GetFontOffsetForIndex(data, 0);
      if (offset >= 0 && stbtt_InitFont(&tmp->info, data, offset)) {
        tmp->ttf_data = data;
        font->loaded = true;
        snprintf(font->path, sizeof(font->path), "%s", paths[i]);

        /* Pre-bake full ASCII 95x95 kerning table (~18 KB) so TTF bytes can be freed immediately. */
        if (tmp->info.kern || tmp->info.gpos) {
          int glyphs[CUI_ASCII_COUNT];
          for (int a = 0; a < CUI_ASCII_COUNT; a++) {
            glyphs[a] = stbtt_FindGlyphIndex(&tmp->info, CUI_ASCII_FIRST + a);
          }
          for (int a = 0; a < CUI_ASCII_COUNT; a++) {
            for (int b = 0; b < CUI_ASCII_COUNT; b++) {
              int ka = stbtt_GetGlyphKernAdvance(&tmp->info, glyphs[a], glyphs[b]);
              if (ka > 32767) ka = 32767;
              if (ka < -32768) ka = -32768;
              font->kern_ascii[a][b] = (int16_t)ka;
            }
          }
        }
        return true;
      }
      free(data);
    }
  }
  return false;
}

static bool pack_all_fonts(uint8_t *atlas_pixels, const TempFontData temps[CUI_FONT_KINDS],
                           unsigned int h_oversample, unsigned int v_oversample) {
  memset(atlas_pixels, 0, (size_t)CUI_ATLAS_W * (size_t)CUI_ATLAS_H);
  stbtt_pack_context pc;
  /* Leave bottom 8 rows free for our guaranteed solid-white fallback texel patch. */
  if (!stbtt_PackBegin(&pc, atlas_pixels, (int)CUI_ATLAS_W, (int)(CUI_ATLAS_H - 8u), (int)CUI_ATLAS_W, 1, NULL)) {
    return false;
  }
  stbtt_PackSetOversampling(&pc, h_oversample, v_oversample);

  bool ok = true;
  for (uint32_t k = 0; k < CUI_FONT_KINDS && ok; k++) {
    UiFont *f = &g_cui.fonts[k];
    const TempFontData *tmp = &temps[k];
    if (!f->loaded || !tmp->ttf_data) continue;
    for (uint32_t s = 0; s < CUI_FONT_SIZE_COUNT && ok; s++) {
      FontSizeMetrics *fm = &f->sizes[s];
      fm->size_px = kBakedSizes[s];
      fm->em_scale = stbtt_ScaleForMappingEmToPixels(&tmp->info, fm->size_px);

      stbtt_pack_range ranges[2];
      memset(ranges, 0, sizeof(ranges));
      ranges[0].font_size = STBTT_POINT_SIZE(fm->size_px);
      ranges[0].first_unicode_codepoint_in_range = CUI_ASCII_FIRST;
      ranges[0].num_chars = CUI_ASCII_COUNT;
      ranges[0].chardata_for_range = fm->ascii;

      ranges[1].font_size = STBTT_POINT_SIZE(fm->size_px);
      ranges[1].array_of_unicode_codepoints = (int *)kExtraCodepoints;
      ranges[1].num_chars = CUI_EXTRA_COUNT;
      ranges[1].chardata_for_range = fm->extra;

      if (!stbtt_PackFontRanges(&pc, tmp->ttf_data, 0, ranges, 2)) {
        ok = false;
        break;
      }

      /* Compute cap height from 'H' so text in [y, y + fontSize] sits optically centered. */
      int bx0 = 0, by0 = 0, bx1 = 0, by1 = 0;
      if (stbtt_GetCodepointBox(&tmp->info, 'H', &bx0, &by0, &bx1, &by1) && by1 > by0) {
        fm->cap_height = (float)(by1 - by0) * fm->em_scale;
      } else {
        fm->cap_height = fm->size_px * 0.70f;
      }
      fm->baseline_off = floorf((fm->size_px + fm->cap_height) * 0.5f + 0.5f);
    }
  }
  stbtt_PackEnd(&pc);
  return ok;
}

bool cui_atlas_init(void) {
  static const char *const sans_paths[] = {
    "C:\\Windows\\Fonts\\segoeui.ttf",
    "C:\\Windows\\Fonts\\arial.ttf",
    "C:\\Windows\\Fonts\\calibri.ttf"
  };
  static const char *const mono_paths[] = {
    "C:\\Windows\\Fonts\\CascadiaMono.ttf",
    "C:\\Windows\\Fonts\\consola.ttf",
    "C:\\Windows\\Fonts\\lucon.ttf"
  };

  TempFontData temps[CUI_FONT_KINDS];
  memset(temps, 0, sizeof(temps));

  load_temp_font(&g_cui.fonts[0], &temps[0], sans_paths, 3);
  if (!load_temp_font(&g_cui.fonts[1], &temps[1], mono_paths, 3) && g_cui.fonts[0].loaded) {
    /* Fallback mono to sans if no monospace font is installed */
    load_temp_font(&g_cui.fonts[1], &temps[1], sans_paths, 3);
  }

  uint8_t *atlas_pixels = (uint8_t *)calloc((size_t)CUI_ATLAS_W * (size_t)CUI_ATLAS_H, 1);
  if (!atlas_pixels) {
    for (uint32_t k = 0; k < CUI_FONT_KINDS; k++) {
      free(temps[k].ttf_data);
      temps[k].ttf_data = NULL;
    }
    return false;
  }

  /* Prefer 2x1 horizontal oversampling for razor-sharp UI text; fall back to 1x1 if tight. */
  if (pack_all_fonts(atlas_pixels, temps, 2, 1)) {
    g_cui.atlas_oversampled = true;
  } else if (pack_all_fonts(atlas_pixels, temps, 1, 1)) {
    g_cui.atlas_oversampled = false;
  } else {
    fprintf(stderr, "CleverUI: Warning - font atlas packing failed\n");
    memset(atlas_pixels, 0, (size_t)CUI_ATLAS_W * (size_t)CUI_ATLAS_H);
  }

  /* Immediately release all raw TTF files (saves ~2-4 MB of resident RAM). */
  for (uint32_t k = 0; k < CUI_FONT_KINDS; k++) {
    free(temps[k].ttf_data);
    temps[k].ttf_data = NULL;
  }

  /* Paint a 4x4 solid-white patch in the reserved bottom strip for tofu fallback glyphs. */
  for (uint32_t py = CUI_ATLAS_H - 6u; py < CUI_ATLAS_H - 2u; py++) {
    for (uint32_t px = 4u; px < 8u; px++) {
      atlas_pixels[py * CUI_ATLAS_W + px] = 255u;
    }
  }
  g_cui.white_u = 6.0f / (float)CUI_ATLAS_W;
  g_cui.white_v = (float)(CUI_ATLAS_H - 4u) / (float)CUI_ATLAS_H;

  bool uploaded = cui_backend_upload_atlas(atlas_pixels, CUI_ATLAS_W, CUI_ATLAS_H);
  free(atlas_pixels);
  return uploaded;
}

void cui_atlas_shutdown(void) {
  for (uint32_t k = 0; k < CUI_FONT_KINDS; k++) {
    g_cui.fonts[k].loaded = false;
  }
}

static uint32_t pick_baked_size_index(uint32_t req_px) {
  float fpx = (float)(req_px < 8u ? 8u : (req_px > 96u ? 96u : req_px));
  for (uint32_t i = 0; i < CUI_FONT_SIZE_COUNT; i++) {
    if (fabsf(kBakedSizes[i] - fpx) < 0.01f) return i;
  }
  /* Prefer smallest baked size >= requested (crisper downscaling than upscaling) */
  for (uint32_t i = 0; i < CUI_FONT_SIZE_COUNT; i++) {
    if (kBakedSizes[i] >= fpx) return i;
  }
  return CUI_FONT_SIZE_COUNT - 1u;
}

static uint32_t decode_utf8(const uint8_t *p, size_t len, size_t *idx) {
  uint8_t b0 = p[*idx];
  if (b0 < 0x80u) { (*idx)++; return (uint32_t)b0; }
  if ((b0 & 0xE0u) == 0xC0u && *idx + 1u < len) {
    uint8_t b1 = p[*idx + 1u];
    if ((b1 & 0xC0u) == 0x80u) {
      *idx += 2u;
      return ((uint32_t)(b0 & 0x1Fu) << 6) | (uint32_t)(b1 & 0x3Fu);
    }
  } else if ((b0 & 0xF0u) == 0xE0u && *idx + 2u < len) {
    uint8_t b1 = p[*idx + 1u], b2 = p[*idx + 2u];
    if ((b1 & 0xC0u) == 0x80u && (b2 & 0xC0u) == 0x80u) {
      *idx += 3u;
      return ((uint32_t)(b0 & 0x0Fu) << 12) | ((uint32_t)(b1 & 0x3Fu) << 6) | (uint32_t)(b2 & 0x3Fu);
    }
  } else if ((b0 & 0xF8u) == 0xF0u && *idx + 3u < len) {
    uint8_t b1 = p[*idx + 1u], b2 = p[*idx + 2u], b3 = p[*idx + 3u];
    if ((b1 & 0xC0u) == 0x80u && (b2 & 0xC0u) == 0x80u && (b3 & 0xC0u) == 0x80u) {
      *idx += 4u;
      return ((uint32_t)(b0 & 0x07u) << 18) | ((uint32_t)(b1 & 0x3Fu) << 12) |
             ((uint32_t)(b2 & 0x3Fu) << 6) | (uint32_t)(b3 & 0x3Fu);
    }
  }
  (*idx)++;
  return 0xFFFDu;
}

static const stbtt_packedchar *lookup_packed_glyph(const FontSizeMetrics *fm, uint32_t cp, uint32_t *out_resolved_cp) {
  if (cp >= (uint32_t)CUI_ASCII_FIRST && cp < (uint32_t)(CUI_ASCII_FIRST + CUI_ASCII_COUNT)) {
    if (out_resolved_cp) *out_resolved_cp = cp;
    return &fm->ascii[cp - (uint32_t)CUI_ASCII_FIRST];
  }
  for (uint32_t i = 0; i < CUI_EXTRA_COUNT; i++) {
    if ((uint32_t)kExtraCodepoints[i] == cp) {
      const stbtt_packedchar *pc = &fm->extra[i];
      if (pc->x1 > pc->x0 && pc->y1 > pc->y0) {
        if (out_resolved_cp) *out_resolved_cp = cp;
        return pc;
      }
      break;
    }
  }
  /* Clean ASCII fallbacks for common punctuation if missing from the font */
  uint32_t fb = 0;
  if (cp == 0x2018 || cp == 0x2019) fb = '\'';
  else if (cp == 0x201C || cp == 0x201D) fb = '"';
  else if (cp == 0x2013 || cp == 0x2014) fb = '-';
  else if (cp == 0x2022 || cp == 0x00B7) fb = '*';
  else if (cp == 0x00D7) fb = 'x';
  if (fb != 0) {
    if (out_resolved_cp) *out_resolved_cp = fb;
    return &fm->ascii[fb - (uint32_t)CUI_ASCII_FIRST];
  }
  if (out_resolved_cp) *out_resolved_cp = 0;
  return NULL;
}

static int lookup_kern(const UiFont *font, uint32_t prev_cp, uint32_t cur_cp) {
  if (prev_cp >= (uint32_t)CUI_ASCII_FIRST && prev_cp < (uint32_t)(CUI_ASCII_FIRST + CUI_ASCII_COUNT) &&
      cur_cp  >= (uint32_t)CUI_ASCII_FIRST && cur_cp  < (uint32_t)(CUI_ASCII_FIRST + CUI_ASCII_COUNT)) {
    return (int)font->kern_ascii[prev_cp - (uint32_t)CUI_ASCII_FIRST][cur_cp - (uint32_t)CUI_ASCII_FIRST];
  }
  return 0;
}

static void emit_glyph_rect(float x0, float y0, float x1, float y1,
                            float u0, float v0, float u1, float v1,
                            const float col[4]) {
  if (!cui_reserve_glyph()) return;
  uint32_t idx = g_cui.glyph_count;
  if (!cui_append_batch_item(BATCH_GLYPH, idx)) return;
  GlyphInstance *g = &g_cui.glyphs[g_cui.glyph_count++];
  g->rect[0] = x0; g->rect[1] = y0; g->rect[2] = x1; g->rect[3] = y1;
  g->uv[0]   = u0; g->uv[1]   = v0; g->uv[2]   = u1; g->uv[3]   = v1;
  memcpy(g->color, col, sizeof(float) * 4u);
}

void cui_draw_text_impl(int32_t x, int32_t y, uint32_t fontSize, uint32_t fontKind,
                        uint32_t rgba, const uint8_t *ptr, size_t n) {
  if (!g_cui.frame_open || !ptr || n == 0u) return;
  if (g_cui.clip_w == 0u || g_cui.clip_h == 0u) return;
  g_cui.text_call_count++;

  uint32_t fk = (fontKind < CUI_FONT_KINDS) ? fontKind : 0u;
  const UiFont *font = &g_cui.fonts[fk];
  float col[4];
  cui_unpack_rgba(rgba, col);
  if (col[3] <= 0.0f) return;

  float req_px = (float)(fontSize < 8u ? 8u : (fontSize > 96u ? 96u : fontSize));
  if (!font->loaded) {
    /* Minimal crisp fallback blocks if system fonts failed to load */
    float adv = req_px * 0.55f;
    float pen = (float)x;
    for (size_t i = 0; i < n; i++) {
      if (ptr[i] > 32u) {
        emit_glyph_rect(pen, (float)y + req_px * 0.15f, pen + adv * 0.8f, (float)y + req_px * 0.85f,
                        g_cui.white_u, g_cui.white_v, g_cui.white_u, g_cui.white_v, col);
      }
      pen += adv;
    }
    return;
  }

  uint32_t si = pick_baked_size_index((uint32_t)req_px);
  const FontSizeMetrics *fm = &font->sizes[si];
  float scale = req_px / fm->size_px;
  float inv_w = 1.0f / (float)CUI_ATLAS_W;
  float inv_h = 1.0f / (float)CUI_ATLAS_H;

  float pen_x = (float)x;
  float pen_y = floorf((float)y + fm->baseline_off * scale + 0.5f);

  size_t i = 0;
  uint32_t prev_cp = 0;
  while (i < n) {
    uint32_t cp = decode_utf8(ptr, n, &i);
    if (cp == '\n' || cp == '\r') {
      prev_cp = 0;
      continue;
    }
    if (cp == '\t') {
      pen_x += fm->ascii[0].xadvance * scale * 4.0f;
      prev_cp = 0;
      continue;
    }
    if (cp < 32u) {
      prev_cp = 0;
      continue;
    }

    uint32_t resolved = 0;
    const stbtt_packedchar *pc = lookup_packed_glyph(fm, cp, &resolved);
    if (pc) {
      if (prev_cp != 0 && resolved != 0) {
        int kern = lookup_kern(font, prev_cp, resolved);
        pen_x += (float)kern * fm->em_scale * scale;
      }
      if (pc->x1 > pc->x0 && pc->y1 > pc->y0) {
        float gx0 = pen_x + pc->xoff * scale;
        float gy0 = pen_y + pc->yoff * scale;
        float gx1 = pen_x + pc->xoff2 * scale;
        float gy1 = pen_y + pc->yoff2 * scale;
        if (fabsf(scale - 1.0f) < 0.001f) {
          gy0 = floorf(gy0 + 0.5f);
          gy1 = gy0 + (pc->yoff2 - pc->yoff);
          if (!g_cui.atlas_oversampled) {
            gx0 = floorf(gx0 + 0.5f);
            gx1 = gx0 + (pc->xoff2 - pc->xoff);
          }
        }
        emit_glyph_rect(gx0, gy0, gx1, gy1,
                        pc->x0 * inv_w, pc->y0 * inv_h,
                        pc->x1 * inv_w, pc->y1 * inv_h, col);
      }
      pen_x += pc->xadvance * scale;
      prev_cp = resolved;
    } else {
      /* Crisp tofu outline box for unsupported non-ASCII glyphs */
      float bw = req_px * 0.55f;
      float bh = fm->cap_height * scale;
      float bx = floorf(pen_x + 1.0f);
      float by = floorf(pen_y - bh);
      float t = 1.0f;
      emit_glyph_rect(bx, by, bx + bw, by + t,
                      g_cui.white_u, g_cui.white_v, g_cui.white_u, g_cui.white_v, col);
      emit_glyph_rect(bx, by + bh - t, bx + bw, by + bh,
                      g_cui.white_u, g_cui.white_v, g_cui.white_u, g_cui.white_v, col);
      emit_glyph_rect(bx, by, bx + t, by + bh,
                      g_cui.white_u, g_cui.white_v, g_cui.white_u, g_cui.white_v, col);
      emit_glyph_rect(bx + bw - t, by, bx + bw, by + bh,
                      g_cui.white_u, g_cui.white_v, g_cui.white_u, g_cui.white_v, col);
      pen_x += bw + 2.0f;
      prev_cp = 0;
    }
  }
}

uint32_t cui_measure_text_impl(uint32_t fontSize, uint32_t fontKind, const uint8_t *ptr, size_t n) {
  if (!ptr || n == 0u) return 0u;
  uint32_t fk = (fontKind < CUI_FONT_KINDS) ? fontKind : 0u;
  const UiFont *font = &g_cui.fonts[fk];
  float req_px = (float)(fontSize < 8u ? 8u : (fontSize > 96u ? 96u : fontSize));
  if (!font->loaded) {
    return (uint32_t)ceilf((float)n * req_px * 0.55f);
  }

  uint32_t si = pick_baked_size_index((uint32_t)req_px);
  const FontSizeMetrics *fm = &font->sizes[si];
  float scale = req_px / fm->size_px;

  float pen_x = 0.0f;
  size_t i = 0;
  uint32_t prev_cp = 0;
  while (i < n) {
    uint32_t cp = decode_utf8(ptr, n, &i);
    if (cp == '\n' || cp == '\r') { prev_cp = 0; continue; }
    if (cp == '\t') { pen_x += fm->ascii[0].xadvance * scale * 4.0f; prev_cp = 0; continue; }
    if (cp < 32u) { prev_cp = 0; continue; }

    uint32_t resolved = 0;
    const stbtt_packedchar *pc = lookup_packed_glyph(fm, cp, &resolved);
    if (pc) {
      if (prev_cp != 0 && resolved != 0) {
        int kern = lookup_kern(font, prev_cp, resolved);
        pen_x += (float)kern * fm->em_scale * scale;
      }
      pen_x += pc->xadvance * scale;
      prev_cp = resolved;
    } else {
      pen_x += req_px * 0.55f + 2.0f;
      prev_cp = 0;
    }
  }
  return pen_x > 0.0f ? (uint32_t)ceilf(pen_x) : 0u;
}
