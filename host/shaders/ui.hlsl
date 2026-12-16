// CleverUI — GPUI-inspired SDF Rounded-Rect + TrueType Glyph HLSL Shader (SM 5.0)
// Native Direct3D 11 backend — pixel-exact mathematical parity with host/shaders/ui.wgsl

cbuffer Globals : register(b0) {
  float2 g_viewport;     // (width, height) in pixels
  float2 g_inv_viewport; // (1/width, 1/height)
  float4 g_flags;        // x = is_srgb_target (0 or 1), y = time_sec, z = 0, w = 0
};

// Direct3D 11 SV_InstanceID is always 0-based (excludes StartInstanceLocation).
// Pass each DrawBatch's base instance offset explicitly via b1.
cbuffer BatchCB : register(b1) {
  uint  g_start_instance;
  uint3 g_batch_pad;
};

struct QuadInstance {
  float4 bounds;     // x, y, w, h (top-left pixel coords)
  float4 params;     // x = radius, y = border_w, z = shadow_blur, w = reserved
  float4 fill_top;   // straight RGBA 0..1
  float4 fill_bot;   // straight RGBA 0..1
  float4 border_col; // straight RGBA 0..1
  float4 shadow_col; // straight RGBA 0..1
};

struct GlyphInstance {
  float4 rect;  // x0, y0, x1, y1 (screen pixels)
  float4 uv;    // u0, v0, u1, v1 (atlas texture space)
  float4 color; // straight RGBA 0..1
};

StructuredBuffer<QuadInstance>  g_quads  : register(t0);
StructuredBuffer<GlyphInstance> g_glyphs : register(t1);
Texture2D<float>                g_atlas  : register(t2);
SamplerState                    g_samp   : register(s0);

static const float2 kCorners[6] = {
  float2(0.0, 0.0),
  float2(1.0, 0.0),
  float2(1.0, 1.0),
  float2(0.0, 0.0),
  float2(1.0, 1.0),
  float2(0.0, 1.0)
};

float2 px_to_ndc(float2 p) {
  return float2(
    p.x * g_inv_viewport.x * 2.0 - 1.0,
    1.0 - p.y * g_inv_viewport.y * 2.0
  );
}

float srgb_chan_to_linear(float c) {
  float lo = c / 12.92;
  float hi = pow(max((c + 0.055) / 1.055, 0.0), 2.4);
  return (c <= 0.04045) ? lo : hi;
}

float4 target_color(float4 col) {
  float4 res = col;
  if (g_flags.x > 0.5) {
    res = float4(
      srgb_chan_to_linear(col.r),
      srgb_chan_to_linear(col.g),
      srgb_chan_to_linear(col.b),
      col.a
    );
  }
  return res;
}

// Signed distance to a rounded box centered at the origin with half-extents b and corner radius r.
float sd_rounded_box(float2 p, float2 b, float r) {
  float rad = clamp(r, 0.0, min(b.x, b.y));
  float2 q = abs(p) - (b - float2(rad, rad));
  return length(max(q, float2(0.0, 0.0))) + min(max(q.x, q.y), 0.0) - rad;
}

// Crisp 1px analytic coverage equivalent to WGSL smoothstep(0.5, -0.5, d),
// written with monotonic saturate() to avoid HLSL descending smoothstep edge cases.
float sdf_aa_coverage(float d) {
  float t = saturate(0.5 - d);
  return t * t * (3.0 - 2.0 * t);
}

// Smooth Gaussian CDF falloff: Phi(-dist / sigma) = 0.5 * erfc(dist / (sqrt(2) * sigma))
float gaussian_shadow_alpha(float dist, float blur) {
  float sigma = max(blur * 0.45, 0.5);
  float t = clamp(dist / sigma, -6.0, 6.0);
  float u = 0.79788456 * (t + 0.044715 * t * t * t);
  return 0.5 * (1.0 - tanh(u));
}

// ---- Pipeline 1: GPUI-style SDF Rounded-Rect Quads ----

struct QuadVertOut {
  float4 clip_pos : SV_Position;
  float2 local_p  : TEXCOORD0;
  nointerpolation uint idx : TEXCOORD1;
};

QuadVertOut vs_quad(uint vid : SV_VertexID, uint inst_id : SV_InstanceID) {
  uint inst_idx = g_start_instance + inst_id;
  QuadInstance q = g_quads[inst_idx];

  float blur = max(q.params.z, 0.0);
  // Expand quad outward generously so soft Gaussian shadows never clip at box bounds.
  bool has_shadow = (blur > 0.0) && (q.shadow_col.a > 0.0);
  float pad = has_shadow ? (blur * 2.5 + 4.0) : 2.0;

  float2 p0 = q.bounds.xy - float2(pad, pad);
  float2 p1 = q.bounds.xy + q.bounds.zw + float2(pad, pad);
  float2 px = lerp(p0, p1, kCorners[vid]);
  float2 center = q.bounds.xy + q.bounds.zw * 0.5;

  QuadVertOut o;
  o.clip_pos = float4(px_to_ndc(px), 0.0, 1.0);
  o.local_p = px - center;
  o.idx = inst_idx;
  return o;
}

float4 ps_quad(QuadVertOut inp) : SV_Target0 {
  QuadInstance q = g_quads[inp.idx];
  float2 half_size = q.bounds.zw * 0.5;
  if (half_size.x <= 0.0 || half_size.y <= 0.0) {
    discard;
  }

  float radius = q.params.x;
  float border_w = max(q.params.y, 0.0);
  float blur = max(q.params.z, 0.0);

  // 1. Box SDF + crisp 1px analytic anti-aliasing
  float d = sd_rounded_box(inp.local_p, half_size, radius);
  float outer_cov = sdf_aa_coverage(d);

  // 2. Vertical gradient fill
  float grad_t = saturate((inp.local_p.y + half_size.y) / max(q.bounds.w, 1.0));
  float4 fill_col = target_color(lerp(q.fill_top, q.fill_bot, grad_t));
  float4 box_pm = float4(fill_col.rgb * fill_col.a, fill_col.a);

  // 3. Inner border band composited Porter-Duff OVER fill (handles opaque, translucent & hollow rings)
  if (border_w > 0.0 && q.border_col.a > 0.0) {
    float4 bcol = target_color(q.border_col);
    float inner_cov = sdf_aa_coverage(d + border_w);
    float border_a = bcol.a * (1.0 - inner_cov);
    float4 border_pm = float4(bcol.rgb * border_a, border_a);
    box_pm = border_pm + box_pm * (1.0 - border_a);
  }
  box_pm *= outer_cov;

  // 4. Soft Gaussian drop shadow offset slightly downward (+0.25 * blur) behind box
  float4 shadow_pm = float4(0.0, 0.0, 0.0, 0.0);
  if (blur > 0.0 && q.shadow_col.a > 0.0) {
    float4 scol = target_color(q.shadow_col);
    float2 sh_offset = float2(0.0, blur * 0.25);
    float d_sh = sd_rounded_box(inp.local_p - sh_offset, half_size, radius);
    float sh_a = gaussian_shadow_alpha(d_sh, blur) * scol.a;
    shadow_pm = float4(scol.rgb * sh_a, sh_a);
  }

  // 5. Premultiplied composite: box OVER shadow
  float4 out_pm = box_pm + shadow_pm * (1.0 - box_pm.a);
  if (out_pm.a <= 0.0005) {
    discard;
  }
  return out_pm;
}

// ---- Pipeline 2: TrueType R8Unorm Font Atlas Glyphs ----

struct GlyphVertOut {
  float4 clip_pos : SV_Position;
  float2 uv       : TEXCOORD0;
  float4 color    : COLOR0;
};

GlyphVertOut vs_glyph(uint vid : SV_VertexID, uint inst_id : SV_InstanceID) {
  uint inst_idx = g_start_instance + inst_id;
  GlyphInstance g = g_glyphs[inst_idx];
  float2 c = kCorners[vid];
  float2 px = lerp(g.rect.xy, g.rect.zw, c);
  float2 uv = lerp(g.uv.xy, g.uv.zw, c);

  GlyphVertOut o;
  o.clip_pos = float4(px_to_ndc(px), 0.0, 1.0);
  o.uv = uv;
  o.color = target_color(g.color);
  return o;
}

float4 ps_glyph(GlyphVertOut inp) : SV_Target0 {
  float cov = g_atlas.Sample(g_samp, inp.uv);
  float a = cov * inp.color.a;
  if (a <= 0.001) {
    discard;
  }
  return float4(inp.color.rgb * a, a);
}
