// CleverUI — GPUI-inspired SDF Rounded-Rect + TrueType Glyph WGSL Shader
// Targets WebGPU / wgpu-native v29 (Zero Rust host)

struct Globals {
  viewport: vec2<f32>,     // (width, height) in pixels
  inv_viewport: vec2<f32>, // (1/width, 1/height)
  flags: vec4<f32>,        // x = is_srgb_target (0 or 1), y = time_sec, z = 0, w = 0
};

struct QuadInstance {
  bounds: vec4<f32>,     // x, y, w, h (top-left pixel coords)
  params: vec4<f32>,     // x = radius, y = border_w, z = shadow_blur, w = reserved
  fill_top: vec4<f32>,   // straight RGBA 0..1
  fill_bot: vec4<f32>,   // straight RGBA 0..1
  border_col: vec4<f32>, // straight RGBA 0..1
  shadow_col: vec4<f32>, // straight RGBA 0..1
};

struct GlyphInstance {
  rect: vec4<f32>,  // x0, y0, x1, y1 (screen pixels)
  uv: vec4<f32>,    // u0, v0, u1, v1 (atlas texture space)
  color: vec4<f32>, // straight RGBA 0..1
};

@group(0) @binding(0) var<uniform> globals: Globals;
@group(0) @binding(1) var<storage, read> quads: array<QuadInstance>;
@group(0) @binding(2) var<storage, read> glyphs: array<GlyphInstance>;
@group(0) @binding(3) var atlas_tex: texture_2d<f32>;
@group(0) @binding(4) var atlas_samp: sampler;

fn px_to_ndc(p: vec2<f32>) -> vec2<f32> {
  return vec2<f32>(
    p.x * globals.inv_viewport.x * 2.0 - 1.0,
    1.0 - p.y * globals.inv_viewport.y * 2.0
  );
}

fn srgb_chan_to_linear(c: f32) -> f32 {
  if (c <= 0.04045) {
    return c / 12.92;
  }
  return pow((c + 0.055) / 1.055, 2.4);
}

fn target_color(col: vec4<f32>) -> vec4<f32> {
  if (globals.flags.x > 0.5) {
    return vec4<f32>(
      srgb_chan_to_linear(col.r),
      srgb_chan_to_linear(col.g),
      srgb_chan_to_linear(col.b),
      col.a
    );
  }
  return col;
}

// Signed distance to a rounded box centered at the origin with half-extents b and corner radius r.
fn sd_rounded_box(p: vec2<f32>, b: vec2<f32>, r: f32) -> f32 {
  let rad = clamp(r, 0.0, min(b.x, b.y));
  let q = abs(p) - (b - vec2<f32>(rad, rad));
  return length(max(q, vec2<f32>(0.0, 0.0))) + min(max(q.x, q.y), 0.0) - rad;
}

// Smooth Gaussian CDF falloff: Phi(-dist / sigma) = 0.5 * erfc(dist / (sqrt(2) * sigma))
fn gaussian_shadow_alpha(dist: f32, blur: f32) -> f32 {
  let sigma = max(blur * 0.45, 0.5);
  let t = clamp(dist / sigma, -6.0, 6.0);
  let u = 0.79788456 * (t + 0.044715 * t * t * t);
  return 0.5 * (1.0 - tanh(u));
}

// ---- Pipeline 1: GPUI-style SDF Rounded-Rect Quads ----

struct QuadVertOut {
  @builtin(position) clip_pos: vec4<f32>,
  @location(0) local_p: vec2<f32>,
  @location(1) @interpolate(flat) idx: u32,
};

@vertex
fn vs_quad(
  @builtin(vertex_index) vid: u32,
  @builtin(instance_index) inst_idx: u32
) -> QuadVertOut {
  var corners = array<vec2<f32>, 6>(
    vec2<f32>(0.0, 0.0),
    vec2<f32>(1.0, 0.0),
    vec2<f32>(1.0, 1.0),
    vec2<f32>(0.0, 0.0),
    vec2<f32>(1.0, 1.0),
    vec2<f32>(0.0, 1.0)
  );

  let q = quads[inst_idx];
  let blur = max(q.params.z, 0.0);
  // Expand quad outward generously so soft Gaussian shadows never clip at box bounds.
  let has_shadow = (blur > 0.0) && (q.shadow_col.a > 0.0);
  let pad = select(2.0, blur * 2.5 + 4.0, has_shadow);

  let p0 = q.bounds.xy - vec2<f32>(pad, pad);
  let p1 = q.bounds.xy + q.bounds.zw + vec2<f32>(pad, pad);
  let px = mix(p0, p1, corners[vid]);
  let center = q.bounds.xy + q.bounds.zw * 0.5;

  var out: QuadVertOut;
  out.clip_pos = vec4<f32>(px_to_ndc(px), 0.0, 1.0);
  out.local_p = px - center;
  out.idx = inst_idx;
  return out;
}

@fragment
fn fs_quad(in: QuadVertOut) -> @location(0) vec4<f32> {
  let q = quads[in.idx];
  let half_size = q.bounds.zw * 0.5;
  if (half_size.x <= 0.0 || half_size.y <= 0.0) {
    discard;
  }

  let radius = q.params.x;
  let border_w = max(q.params.y, 0.0);
  let blur = max(q.params.z, 0.0);

  // 1. Box SDF + crisp 1px analytic anti-aliasing
  let d = sd_rounded_box(in.local_p, half_size, radius);
  let outer_cov = smoothstep(0.5, -0.5, d);

  // 2. Vertical gradient fill
  let grad_t = clamp((in.local_p.y + half_size.y) / max(q.bounds.w, 1.0), 0.0, 1.0);
  let fill_col = target_color(mix(q.fill_top, q.fill_bot, grad_t));
  var box_pm = vec4<f32>(fill_col.rgb * fill_col.a, fill_col.a);

  // 3. Inner border band composited Porter-Duff OVER fill (handles opaque, translucent & hollow rings)
  if (border_w > 0.0 && q.border_col.a > 0.0) {
    let bcol = target_color(q.border_col);
    let inner_cov = smoothstep(0.5, -0.5, d + border_w);
    let border_a = bcol.a * (1.0 - inner_cov);
    let border_pm = vec4<f32>(bcol.rgb * border_a, border_a);
    box_pm = border_pm + box_pm * (1.0 - border_a);
  }
  box_pm = box_pm * outer_cov;

  // 4. Soft Gaussian drop shadow offset slightly downward (+0.25 * blur) behind box
  var shadow_pm = vec4<f32>(0.0, 0.0, 0.0, 0.0);
  if (blur > 0.0 && q.shadow_col.a > 0.0) {
    let scol = target_color(q.shadow_col);
    let sh_offset = vec2<f32>(0.0, blur * 0.25);
    let d_sh = sd_rounded_box(in.local_p - sh_offset, half_size, radius);
    let sh_a = gaussian_shadow_alpha(d_sh, blur) * scol.a;
    shadow_pm = vec4<f32>(scol.rgb * sh_a, sh_a);
  }

  // 5. Premultiplied composite: box OVER shadow
  let out_pm = box_pm + shadow_pm * (1.0 - box_pm.a);
  if (out_pm.a <= 0.0005) {
    discard;
  }
  return out_pm;
}

// ---- Pipeline 2: TrueType R8Unorm Font Atlas Glyphs ----

struct GlyphVertOut {
  @builtin(position) clip_pos: vec4<f32>,
  @location(0) uv: vec2<f32>,
  @location(1) color: vec4<f32>,
};

@vertex
fn vs_glyph(
  @builtin(vertex_index) vid: u32,
  @builtin(instance_index) inst_idx: u32
) -> GlyphVertOut {
  var corners = array<vec2<f32>, 6>(
    vec2<f32>(0.0, 0.0),
    vec2<f32>(1.0, 0.0),
    vec2<f32>(1.0, 1.0),
    vec2<f32>(0.0, 0.0),
    vec2<f32>(1.0, 1.0),
    vec2<f32>(0.0, 1.0)
  );

  let g = glyphs[inst_idx];
  let c = corners[vid];
  let px = mix(g.rect.xy, g.rect.zw, c);
  let uv = mix(g.uv.xy, g.uv.zw, c);

  var out: GlyphVertOut;
  out.clip_pos = vec4<f32>(px_to_ndc(px), 0.0, 1.0);
  out.uv = uv;
  out.color = target_color(g.color);
  return out;
}

@fragment
fn fs_glyph(in: GlyphVertOut) -> @location(0) vec4<f32> {
  let cov = textureSample(atlas_tex, atlas_samp, in.uv).r;
  let a = cov * in.color.a;
  if (a <= 0.001) {
    discard;
  }
  return vec4<f32>(in.color.rgb * a, a);
}
