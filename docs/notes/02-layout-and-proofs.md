# Modular library, `LayoutBox` auto-layout, and formal proofs

The `clever_ui` package (`clever.toml` plus 19 `.clvr` files under `src/`, 1,945 lines total) is structured into six focused submodules with zero application-specific code. All 24 formal safety laws live in [src/proofs/laws.clvr](../../src/proofs/laws.clvr) and are checked by CleverLang's bit-vector SAT and LRAT kernel with zero Lean fallbacks, zero extern axioms, and zero vacuous preconditions.

## Modular `src/` package breakdown

Consumers import the entire library via `import clever_ui.*` through [src/clever_ui.clvr](../../src/clever_ui.clvr) or import individual submodules directly.

| Module and file | Lines | Key public exports |
|---|---:|---|
| [src/clever_ui.clvr](../../src/clever_ui.clvr) | 13 | `public import self.{math,gpu,theme,core,widgets,app}.*` |
| [src/math/scalar.clvr](../../src/math/scalar.clvr) | 31 | `satSub`, `satAddClamped`, `clampU32`, `clampI32`, `minU32`, `maxU32`, `i32ToNonNegU32` |
| [src/math/rect.clvr](../../src/math/rect.clvr) | 122 | `RectU`, `RectI`, `rectU`, `rectI`, `pointInRect`, `RectI.contains`, `clipX/Y/W/H`, `intersectX/Y/W/H`, `clampRectToWindow`, `intersectRect`, `clampScroll`, `sliderPosToVal`, `sliderValToPos` |
| [src/math/color.clvr](../../src/math/color.clvr) | 22 | `packRgba`, `withAlpha`, `rgbaR`, `rgbaG`, `rgbaB`, `rgbaA` |
| [src/math/layout_math.clvr](../../src/math/layout_math.clvr) | 68 | `insetPos`, `insetSpan`, `splitFirst`, `splitSecond`, `layoutAdvance`, `gridCellSpan`, `gridCellPos` |
| [src/gpu/capability.clvr](../../src/gpu/capability.clvr) | 122 | `FONT_SANS`, `FONT_MONO`, `gpuProtocolStep`, `gpuRunBalanced`, `UiGpuModel`, `cap class UiGpu` (8 pinned `cui_gpu_*` externs) |
| [src/theme/theme.clvr](../../src/theme/theme.clvr) | 153 | `ACCENT_CYAN`..`ACCENT_ROSE`, `ACCENT_COUNT`, `AccentPalette`, `accentPalette`, `accentLabel`, `Theme`, `makeTheme` |
| [src/core/format.clvr](../../src/core/format.clvr) | 104 | `bufPutByte`, `bufPutBytes`, `bufPutU32`, `bufPutU32Pad2`, `bufPutI32`, `fmtU32`, `fmtI32`, `fmtU32Suffix`, `fmtPair`, `fmtRatio`, `fmtLabelU32`, `fmtLabelI32`, `fmtLabelBytes` |
| [src/core/context.clvr](../../src/core/context.clvr) | 250 | `MOUSE_LMB_*`, `KEY_*`, `UiInput`, `UiPersist`, `uiPersistDefault`, `Ui`, `uiNew`, `beginFrame`, `endFrame`, `setTheme`, `setInputBlocked`, clip and hit-test helpers, low-level `emit*` methods |
| [src/core/layout.clvr](../../src/core/layout.clvr) | 178 | `LayoutBox`, `layoutBox`, `layoutBoxFromRect`, `Ui.viewportBox`, `Ui.cursorBox`, `inset`, `takeTop`, `takeLeft`, `space`, `spaceX`, `splitH`, `splitV`, `gridCell`, `Ui.padded`, `Ui.column`, `Ui.row` |
| [src/widgets/containers.clvr](../../src/widgets/containers.clvr) | 131 | `card`, `cardBox`, `panel`, `pillBadge`, `divider`, `heading`, `label`, `mutedLabel`, `monoLabel`, `metricRow`, `metricPair` |
| [src/widgets/button.clvr](../../src/widgets/button.clvr) | 178 | `BTN_PRIMARY`..`BTN_DANGER`, `button`, `smallButton`, `tabBarFrame`, `tabItem`, `tabBar`, `colorSwatch` |
| [src/widgets/controls.clvr](../../src/widgets/controls.clvr) | 131 | `toggle`, `checkbox`, `slider`, `progressBar` |
| [src/widgets/text_input.clvr](../../src/widgets/text_input.clvr) | 88 | `textInput` |
| [src/widgets/scroll_area.clvr](../../src/widgets/scroll_area.clvr) | 63 | `scrollArea` |
| [src/widgets/modal.clvr](../../src/widgets/modal.clvr) | 72 | `MODAL_OPEN`, `MODAL_CANCELLED`, `MODAL_CONFIRMED`, `modalDialog` |
| [src/widgets/chart.clvr](../../src/widgets/chart.clvr) | 52 | `sparkline` |
| [src/app/app.clvr](../../src/app/app.clvr) | 200 | `appProtocolStep`, `appRunBalanced`, `UiAppModel`, `cap class UiApp` (`cui_app_*`), `beginUi`, `endUi`, `frame`, `frameStyled` |
| [src/proofs/laws.clvr](../../src/proofs/laws.clvr) | 152 | All 26 machine-checked `proof by bv` laws |

### App-owned window & frame loop (`src/app/app.clvr`)

[src/app/app.clvr](../../src/app/app.clvr) exposes `cap class UiApp models UiAppModel` (`public import self.app.*`) so standalone CleverLang applications own `export partial fun appMain(app: &mut UiApp, gpu: &mut UiGpu): U32`, keep application state in normal local CleverLang variables, open their window explicitly with `app.openWindow(title, width, height)`, and drive frames with `while (app.nextFrame()) { app.frameStyled(...) { ui, g -> ... } }` before calling `app.close()`. Both example packages pin `clever_ui::UiApp` and its methods in their `clever.lock` files ([examples/hello_counter/clever.lock](../../examples/hello_counter/clever.lock): 182 items; [examples/studio/clever.lock](../../examples/studio/clever.lock): 200 items).

## Immediate-mode context and interaction model

[src/core/context.clvr](../../src/core/context.clvr) decouples the `Ui` context from any application-specific memory layout. Consumer apps construct `UiInput` (per-frame inputs from the host) and `UiPersist` (persistent interaction IDs and rendering flags), call `uiNew(input, persist, theme)`, bracket rendering with `ui.beginFrame(gpu)` and `ui.endFrame(gpu)`, and store `ui.hotId`, `ui.activeId`, `ui.focusedId`, `ui.quads`, and `ui.texts` back into their own state slots.

```clever
data UiInput(
	val winW: U32,
	val winH: U32,
	val mouseX: I32,
	val mouseY: I32,
	val mouseBtns: U32,
	val wheelDelta: I32,
	val keyCode: U32,
	val charCode: U32
)

data UiPersist(
	val activeId: U32,
	val focusedId: U32,
	val ticks: U32,
	val inputBlocked: Bool,
	val shadowsOn: Bool,
	val gradientsOn: Bool,
	val cardRadius: U32
)
```

Three rules govern widget interaction across frames:

1. **Overflow-safe, clip-aware hit-testing (`Ui.hit` and `Ui.hitRect`).** `Ui.hit(x, y, w, h)` returns `false` when `inputBlocked` is true or `w == 0` or `h == 0`. Otherwise it widens coordinates and `this.clip` to `I64` inside `pointInRect` and `Ui.hit`, preventing `I32` wraparound on off-screen scrolled rows. A pointer hits a widget only when it falls inside both the widget box and the active hardware scissor `clip`.
2. **Hot, active, and focused widget IDs (`Ui.clickInteract`).** `uiNew` resets `hotId` to `0` each frame. A hovered widget sets `activeId = id` on `lmbPressed` only when `activeId == 0`, preventing two widgets from capturing one press. Clickable widgets fire on `lmbReleased` while hovered; sliders update continuously while `activeId == id && (lmbHeld || lmbPressed)`. Inside `Ui.endFrame`, if `!this.lmbHeld && !this.lmbPressed`, `activeId` resets to `0` so no control remains stuck.
3. **Modal input isolation (`Ui.setInputBlocked`).** When a modal is open, the app passes `inputBlocked = true` in `UiPersist` while drawing background tabs so background controls ignore pointer and keyboard input. Before calling `Ui.modalDialog`, the app calls `ui.setInputBlocked(false)` and `ui.resetClip(gpu)`.

### Zero-allocation stack text formatting

[src/core/format.clvr](../../src/core/format.clvr) provides 13 stack-buffer formatting functions (`bufPutByte`, `bufPutBytes`, `bufPutU32`, `bufPutU32Pad2`, `bufPutI32`, `fmtU32`, `fmtI32`, `fmtU32Suffix`, `fmtPair`, `fmtRatio`, `fmtLabelU32`, `fmtLabelI32`, `fmtLabelBytes`). Widgets format numbers into fixed stack arrays (`Array<U8, 8>` through `Array<U8, 56>`) and pass `&Slice<U8>` plus the returned byte count to `gpu.drawTextSlice` (`cui_gpu_draw_text_slice`). Every write checks `idx < buf.len` before indexing.

## `LayoutBox` auto-layout API

[src/core/layout.clvr](../../src/core/layout.clvr) provides single-pass, overflow-free auto-layout backed by the six formally proved functions in [src/math/layout_math.clvr](../../src/math/layout_math.clvr).

```clever
data LayoutBox(
	val x: I32,
	val y: I32,
	val w: U32,
	val h: U32,
	val curX: I32,
	val curY: I32,
	val gap: U32
)
```

| Constructor or method | Signature | Behavior |
|---|---|---|
| `layoutBox` / `layoutBoxFromRect` | `(x, y, w, h, gap): LayoutBox` / `(r: RectI, gap): LayoutBox` | Initializes a `LayoutBox` with cursor `(curX, curY)` at `(x, y)` and inter-item `gap`. |
| `Ui.viewportBox` | `(&this, gap: U32): LayoutBox` | Returns a root `LayoutBox` spanning `(0, 0, this.winW, this.winH)`. |
| `Ui.cursorBox` | `(&this, h: U32, gap: U32): LayoutBox` | Wraps `Ui`'s current container cursor `(curX, curY, curW, h)` in a `LayoutBox`. |
| `LayoutBox.rect` | `(&this): RectI` | Converts box bounds `(x, y, w, h)` to a `RectI`. |
| `LayoutBox.remainingW` / `remainingH` | `(&this): U32` | Returns remaining horizontal or vertical span from `(curX, curY)` using `satSub`. |
| `LayoutBox.rest` / `restH` | `(&this): LayoutBox` | Returns a fresh `LayoutBox` covering the unconsumed region below `curY` (`rest`) or to the right of `curX` (`restH`). |
| `LayoutBox.inset` | `(&this, pad: U32): LayoutBox` | Insets all four sides by `pad` px using `minU32(pad, span >> 1)` and `insetSpan`, guaranteed contained inside the outer box. |
| `LayoutBox.takeTop` | `(&mut this, itemH: U32): RectI` | Allocates a full-width row at `curY` clamped to `remainingH()`, then advances `curY` via proved `layoutAdvance`. |
| `LayoutBox.takeLeft` | `(&mut this, itemW: U32, itemH: U32): RectI` | Allocates a horizontal slot at `(curX, curY)` clamped to remaining bounds, then advances `curX` via `layoutAdvance`. |
| `LayoutBox.space` / `spaceX` | `(&mut this, px: U32)` | Advances `curY` or `curX` by `px` px (with `0` extra gap) clamped to box bounds. |
| `LayoutBox.splitH` | `(&this, pct: U32, gap: U32): (LayoutBox, LayoutBox)` | Splits width by percentage `pct` (`0..100`) using proved `splitFirst` and `splitSecond` so left and right panes sum to `satSub(w, g)`. |
| `LayoutBox.splitV` | `(&this, topH: U32, gap: U32): (LayoutBox, LayoutBox)` | Splits height into a top box of `minU32(topH, h)` and a bottom remainder box separated by `gap`. |
| `LayoutBox.gridCell` | `(&this, col: U32, cols: U32, gap: U32, rowH: U32): RectI` | Computes the `col`-th cell in a uniform `cols`-column row at `curY` using proved `gridCellSpan` and `gridCellPos`. |
| `Ui.padded` | `(gpu, box, pad) { g, inner -> ... }` | Receiver-lambda scope that insets `box` by `pad`, updates `Ui`'s cursor, runs `body`, and restores the cursor. |
| `Ui.column` / `Ui.row` | `(gpu, box) { g, b -> ... }` | Receiver-lambda scopes that hand a mutable `&mut LayoutBox` into `body` for vertical (`takeTop`) or horizontal (`takeLeft`) stacking. |
| `Ui.cardBox` | `(gpu, r: RectI, gap: U32, title) { g, col -> ... }` | Draws a styled card across `r` and passes a pre-inset inner `&mut LayoutBox` (`r.x + 20, r.y + 48, satSub(r.w, 40), satSub(r.h, 64)`) to `body`. |

[examples/hello_counter/src/hello_counter.clvr](../../examples/hello_counter/src/hello_counter.clvr) (205 lines) builds its entire 960x600 interface from `viewportBox`, `takeTop`, `inset`, `takeLeft`, `rest`, `restH`, `splitH(50u32, 18u32)`, `cardBox`, and `gridCell` with zero hard-coded pixel positions.

## Widget catalog

Widgets live across seven modules in `src/widgets/`:

| Module | Widget or helper | Signature summary and behavior |
|---|---|---|
| `containers.clvr` | `Ui.card` | `(gpu, x, y, w, h, title) { g -> ... }`: Rounded gradient card (`radius` clamped to `4..20` px, `1px` border, `12px` drop shadow), `18px` title, pushes inner cursor `(x + 20, y + 48, w - 40)`, restores cursor on exit. |
| `containers.clvr` | `Ui.cardBox` | `(gpu, r: RectI, gap, title) { g, col -> ... }`: Styled card integrated with an inner `&mut LayoutBox` for zero-coordinate child stacking. |
| `containers.clvr` | `Ui.panel` | `(gpu, x, y, w, h, radius, fillTop, fillBot, borderRgba, shadowBlur) { g -> ... }`: Generic styled container with inner cursor `(x + 14, y + 12, w - 28)`. |
| `containers.clvr` | `Ui.pillBadge` | `(gpu, x, y, w, h, bg, border, fg, fontKind, text)`: Full-pill badge (`radius = h >> 1`) with `1px` border and centered `13px` label. |
| `containers.clvr` | `Ui.divider`, typography, metrics | `divider`, `heading` (18 px), `label` (15 px), `mutedLabel` (13 px), `monoLabel` (13 px mono), `metricRow` (key + `I32`), and `metricPair` (key + `"a, b"`). |
| `button.clvr` | `Ui.button` | `(gpu, id, x, y, w, h, variant, label): Bool`: Four variants (`BTN_PRIMARY=0`, `BTN_SECONDARY=1`, `BTN_OUTLINE=2`, `BTN_DANGER=3`). Depresses `1px` while pressed, renders `15px` centered label, returns `true` on release inside bounds. |
| `button.clvr` | `Ui.smallButton` | `(gpu, id, x, y, w, h, accented, label): Bool`: Compact `13px` button (`8px` radius) in accented or neutral style. |
| `button.clvr` | `Ui.tabBarFrame`, `Ui.tabItem`, `Ui.tabBar` | Composable tab bar frame and items, plus 4-tab `tabBar(gpu, baseId, x, y, w, h, activeTab, l0, l1, l2, l3): U32` laid out with proved `gridCellSpan` and `gridCellPos`. |
| `button.clvr` | `Ui.colorSwatch` | `(gpu, id, x, y, size, swatchIdx, selected): Bool`: Circular accent swatch (`radius = size >> 1`) with white ring, `8px` glow, and centered dot when selected. |
| `controls.clvr` | `Ui.toggle` | `(gpu, id, x, y, on, label): Bool`: `42x22` pill switch (`196x24` hit box) with `16x16` knob and `15px` label. |
| `controls.clvr` | `Ui.checkbox` | `(gpu, id, x, y, checked, label): Bool`: `20x20` rounded box (`5px` radius, `204x24` hit box) with `10x10` inner check pip and `15px` label. |
| `controls.clvr` | `Ui.slider` | `(gpu, id, x, y, w, h, minV, maxV, curV): U32`: `8px` recessed track, gradient fill, and circular knob (`18px` idle, `20px` hovered or active with `8px` glow). Backed by proved `sliderPosToVal` and `sliderValToPos`. |
| `controls.clvr` | `Ui.progressBar` | `(gpu, x, y, w, h, pct0)`: Clamps `pct0` to `0..100`, draws a full-pill track and gradient fill width via `sliderValToPos`. |
| `text_input.clvr` | `Ui.textInput` | `(gpu, id, x, y, w, h, textBuf, curLen0, maxLen0, placeholder): (U32, Bool)`: Click to focus (`2px` accent border and `8px` glow), clips text via `pushIntersectClip`, edits printable ASCII `32..126` with Backspace, Enter, and Escape, renders placeholder when empty, and places a blinking `2px` caret via `gpu.measureTextSlice`. |
| `scroll_area.clvr` | `Ui.scrollArea` | `(gpu, x, y, w, h, contentH, scrollY0) { g, sy -> ... }: U32`: Clamps scroll via `clampScroll`, handles wheel input (`clampI32(wheelDelta, -16, 16) * 36` px), pushes an intersected hardware scissor clip, restores the prior clip, and draws a `10px` proportional scrollbar (minimum `36px` thumb). |
| `modal.clvr` | `Ui.modalDialog` | `(gpu, baseId, title, line1, line2, line3, badgeText): U32`: Full-window dimmed scrim, centered `460x250` elevated card (`24px` drop shadow and top accent bar), close `X`, `Cancel`, and `Confirm`. Returns `MODAL_CONFIRMED` (`2`), `MODAL_CANCELLED` (`1`), or `MODAL_OPEN` (`0`). |
| `chart.clvr` | `Ui.sparkline` | `(gpu, x, y, w, h, samples, baseOffset, count, headIdx)`: App-agnostic ring-buffer bar chart drawing 3 horizontal gridlines and `count` rounded gradient bars sized via `gridCellSpan` and `gridCellPos`. |

### Dual themes and five accent palettes

[src/theme/theme.clvr](../../src/theme/theme.clvr) builds a `Theme` via `makeTheme(dark: Bool, accentIdx: U32)` combining two surface palettes with five accent palettes (`accentPalette(0..4)`):

- **Surfaces.** Dark Slate (`bgApp = 0x0F1117FF`, top bar `0x141720FF`, sidebar `0x12151DFF`, cards `0x1B1F2BFF` to `0x161924FF`, text `0xEDF2F8FF`) and Porcelain Light (`bgApp = 0xF2F5FAFF`, top bar `0xFFFFFFFF`, sidebar `0xF8FAFDFF`, cards `0xFFFFFFFF` to `0xFAFBFDFF`, text `0x0F172AFF`).
- **Accents.** `0` Cyber Cyan (`0x06B6D4FF`), `1` Emerald (`0x10B981FF`), `2` Violet (`0x8B5CF6FF`), `3` Amber (`0xF59E0BFF`), and `4` Rose (`0xF43F5EFF`).

## Consumer app state layouts

Because `clever_ui` keeps application state out of the library, each consumer package defines its own slot map on top of the shared `mem[0..9]` telemetry convention:

- **Studio ([examples/studio/src/studio.clvr](../../examples/studio/src/studio.clvr), 6 `.clvr` files, 947 lines).** Owns `appMain(app: &mut UiApp, gpu: &mut UiGpu): U32`, allocates local stack `mem: Array<I32, 64>` and `textBuf: Array<U8, 64>` (zero host-allocated state buffers), opens a `1280x720` window, drives `while (app.nextFrame())`, and reports optional stats via `app.reportStat` / `app.reportText` for `--capture` QA.
  - **Studio 1280x720 workspace.** Top bar (`y = 0..52`, `26 LAWS PROVED` badge, uniform 4-tab `tabBar` IDs `100..103`, `Open Modal` `104`, Theme toggle `105`), left sidebar (`x = 0..236`, nav `110..113`, 5 swatches `120..124`, live telemetry, `26 / 26 BV Laws` / `Pure Clever / AppMain` footer card), and 4 modular tab files: `tab_overview.clvr` (Overview), `tab_widgets.clvr` (Widgets gallery with flush right-aligned slider readouts), `tab_inspector.clvr` (all 26 of 26 BV laws at 21 px pitch with `PROVED` badges, `UiGpu` lifecycle diagram, and live telemetry), and `tab_scroll_modal.clvr` (24-item hardware-clipped `ScrollArea` and elevated modal launcher).
- **Hello CleverUI ([examples/hello_counter/src/hello_counter.clvr](../../examples/hello_counter/src/hello_counter.clvr), 179 lines).** Uses normal typed local CleverLang variables (`counter`, `dark`, `accent`, `intensity`, `shadows`, `gradients`, `status`, `greeting: Array<U8, 64>`, `greetingLen` -- zero raw `mem[]` arrays!) inside `appMain` to build a responsive 960x600 two-column `LayoutBox` app.

## Formally proved laws (26 of 26 in Clever kernel)

CleverLang's `proof by bv` kernel operates over fixed-width unsigned words (`U8..U128`) and `Bool`. It bit-blasts each law into CNF, runs a SAT solver, and verifies the resulting LRAT proof certificate inside CleverLang's kernel with no external prover axioms. All 26 laws in [src/proofs/laws.clvr](../../src/proofs/laws.clvr) record `"status": "proven (clever kernel)"` and `"message": "bv"` in `build/clever_ui.proofs.json` and pass both `clever prove --verify` and `clever laws --vacuity` (0 vacuous preconditions).

| # | Law name | Formal claim | Kernel status | UI or GPU bug prevented |
|---|---|---|---|---|
| 1 | `satSub_bounded` | `satSub(a, b) <= a` | `proven (clever kernel)` (`bv`) | Prevents unsigned subtraction from wrapping upward when computing inner margins or scroll limits. |
| 2 | `satSub_add_recover` | `a < b \|\| satSub(a, b) + b == a` | `proven (clever kernel)` (`bv`) | Guarantees exact arithmetic recovery whenever `a >= b` with no off-by-one loss in layout widths. |
| 3 | `satAddClamped_le_hi` | `satAddClamped(a, b, hi) <= hi` | `proven (clever kernel)` (`bv`) | Prevents `U32` addition wraparound past a layout ceiling `hi`. |
| 4 | `clampU32_in_bounds` | `lo > hi \|\| (clampU32(v, lo, hi) >= lo && clampU32(v, lo, hi) <= hi)` | `proven (clever kernel)` (`bv`) | Keeps card radii, percentages, tab indices, and color channels inside valid bounds. |
| 5 | `clampU32_idempotent` | `lo > hi \|\| clampU32(clampU32(v, lo, hi), lo, hi) == clampU32(v, lo, hi)` | `proven (clever kernel)` (`bv`) | Ensures repeated clamping across parent and child widgets does not drift values. |
| 6 | `clip_x_within_window` | `clipX(x, winW) + clipW(x, w, winW) <= winW` | `proven (clever kernel)` (`bv`) | Prevents D3D11 `RSSetScissorRects` and `wgpu` scissor validation failures from horizontal overrun or `x + w` overflow. |
| 7 | `clip_y_within_window` | `clipY(y, winH) + clipH(y, h, winH) <= winH` | `proven (clever kernel)` (`bv`) | Prevents vertical scissor overrun or `y + h` overflow past render-target height. |
| 8 | `intersect_contained_in_parent` | `intersectW(ax, aw, bx, bw, winW) <= clipW(ax, aw, winW) && intersectW(ax, aw, bx, bw, winW) <= clipW(bx, bw, winW)` | `proven (clever kernel)` (`bv`) | Guarantees nested clip regions (`textInput`, `scrollArea`) never widen past their parent clip. |
| 9 | `intersect_within_window` | `intersectX(clipX(ax, winW), clipX(bx, winW)) + intersectW(ax, aw, bx, bw, winW) <= winW` | `proven (clever kernel)` (`bv`) | Guarantees every intersected scissor rectangle satisfies render-target containment without overflow. |
| 10 | `clampScroll_bounded` | `clampScroll(offset, contentH, viewH) <= satSub(contentH, viewH)` | `proven (clever kernel)` (`bv`) | Stops wheel or button scrolling from overshooting past the last item or wrapping scroll offsets. |
| 11 | `clampScroll_fits_zero` | `contentH > viewH \|\| clampScroll(offset, contentH, viewH) == 0u32` | `proven (clever kernel)` (`bv`) | Locks scroll offset at `0` whenever content fits within the viewport, avoiding empty scroll gaps. |
| 12 | `sliderPosToVal_in_range` | `minV > maxV \|\| (sliderPosToVal(relX, trackW, minV, maxV) >= minV && sliderPosToVal(relX, trackW, minV, maxV) <= maxV)` | `proven (clever kernel)` (`bv`) | Keeps dragged slider values strictly inside `[minV, maxV]` across all `U32` ranges using `U64` intermediate math. |
| 13 | `sliderPosToVal_endpoints` | `minV > maxV \|\| trackW == 0u32 \|\| (sliderPosToVal(0u32, trackW, minV, maxV) == minV && sliderPosToVal(trackW, trackW, minV, maxV) == maxV)` | `proven (clever kernel)` (`bv`) | Guarantees dragging to either track edge reaches exact `minV` and `maxV` with no rounding dead-zone. |
| 14 | `sliderValToPos_in_track` | `sliderValToPos(v, minV, maxV, trackW) <= trackW` | `proven (clever kernel)` (`bv`) | Prevents slider fill bars, knobs, progress fills, and scrollbar thumbs from drawing past track width. |
| 15 | `packRgba_roundtrip` | `r > 255u32 \|\| g > 255u32 \|\| b > 255u32 \|\| a > 255u32 \|\| (rgbaR..A(packRgba(r, g, b, a)) == (r, g, b, a))` | `proven (clever kernel)` (`bv`) | Guarantees lossless `0xRRGGBBAA` channel packing with no bit-shift collision. |
| 16 | `withAlpha_preserves_rgb` | `(withAlpha(rgba, a) & 0xFFFFFF00u32) == (rgba & 0xFFFFFF00u32)` | `proven (clever kernel)` (`bv`) | Ensures glow, backdrop, and hover alpha changes never corrupt RGB channels. |
| 17 | `gpu_balanced_frame_ok` | `gpuRunBalanced(false, false) == 0u32` | `proven (clever kernel)` (`bv`) | Proves `beginFrame -> drawQuad -> endFrame` closes the render pass (`frameOpen == false`) with zero protocol errors. |
| 18 | `gpu_draw_outside_frame_errors` | `(op != 1u32 && op != 2u32 && op != 3u32) \|\| ((gpuProtocolStep(false, false, op) & 2u32) != 0u32)` | `proven (clever kernel)` (`bv`) | Proves any `setClip` (`1`), `drawQuad` (`2`), or `drawText` (`3`) outside an open frame raises the protocol error flag. |
| 19 | `inset_contained_in_outer` | `span > 0xFFFFFFFFu32 - x \|\| (insetPos(x, pad, span) >= x && insetSpan(span, pad) <= span && insetPos(x, pad, span) + insetSpan(span, pad) <= x + span)` | `proven (clever kernel)` (`bv`) | Guarantees `LayoutBox.inset(pad)` stays strictly contained within the outer box even when `2 * pad > span`. |
| 20 | `splitTwo_sums_to_avail` | `splitFirst(total, gap, pct) + splitSecond(total, gap, pct) == satSub(total, gap)` | `proven (clever kernel)` (`bv`) | Guarantees `LayoutBox.splitH` distributes every available pixel with zero gap drift or overlap between panes. |
| 21 | `splitFirst_endpoints` | `splitFirst(total, gap, 0u32) == 0u32 && splitFirst(total, gap, 100u32) == satSub(total, gap)` | `proven (clever kernel)` (`bv`) | Guarantees `0%` and `100%` splits hit exact boundary widths without rounding loss. |
| 22 | `layoutAdvance_bounded` | `layoutAdvance(cursor, itemSize, gap, limit) <= limit && (cursor > limit \|\| layoutAdvance(cursor, itemSize, gap, limit) >= cursor)` | `proven (clever kernel)` (`bv`) | Keeps `takeTop`, `takeLeft`, `space`, and `spaceX` monotonic and bounded by container size on small viewports. |
| 23 | `gridCellSpan_bounded` | `gridCellSpan(total, cols, gap) <= total && (cols != 0 \|\| == 0) && (cols != 1 \|\| == total) && (cols < 2 \|\| <= satSub(total, gap))` | `proven (clever kernel)` (`bv`) | Prevents divide-by-zero when `cols == 0` and guarantees grid cells fit inside the row width even when gaps exceed `total`. |
| 24 | `gridCellPos_bounded` | `gridCellPos(origin, col, cellW, gap, limit) <= limit && (origin > limit \|\| gridCellPos(origin, col, cellW, gap, limit) >= origin)` | `proven (clever kernel)` (`bv`) | Guarantees every uniform grid cell origin stays within `[origin, limit]` without `col * (cellW + gap)` overflow. |
| 25 | `app_balanced_lifecycle_ok` | `appRunBalanced(false, false) == 0u32` | `proven (clever kernel)` (`bv`) | Proves `openWindow -> nextFrame -> close` closes cleanly with zero window-protocol errors. |
| 26 | `app_frame_outside_window_errors` | `(op != 1u32 && op != 2u32) \|\| ((appProtocolStep(false, false, op) & 2u32) != 0u32)` | `proven (clever kernel)` (`bv`) | Proves calling `nextFrame` (`1`) or `close` (`2`) before `openWindow` raises the protocol error flag. |

### Proof-backed C optimization (`--use-proofs`)

Running `clever trust src/proofs/laws.clvr --target c --use-proofs build/clever_ui.proofs.json --verify` feeds all 26 kernel-verified laws into the C backend optimizer. Across the 31 verified math and protocol functions in the proof module, the compiler statically removes runtime overflow and division trap checks, leaves only 4 overflow trap sites, and validates 31 of 31 optimizer functions.
