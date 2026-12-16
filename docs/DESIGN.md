# Design System: SYncLaser Studio

**Product:** SYncLaser Studio (Native Windows Direct2D / DirectWrite Desktop Application)
**Design Archetype:** Quiet-Luxury Creative SaaS (Optical Darkroom)
**Liveliness Dials:** `ENERGY 1 (Calm)` | `RHYTHM 2 (Consistent with hero break)` | `MOTION 2 (Purposeful damped transitions, zero loops)`

---

## 1. Visual Theme & Atmosphere

SYncLaser Studio is a live laser-mapping instrument for stage and VJ operators working in dark control booths. The interface acts as a calm, precision optical darkroom where the live laser projection viewport is the undisputed visual hero (occupying 62%+ of the window width).

Rather than generic sci-fi neon-cyan cockpits or AI-template purple-glow dashboards, SYncLaser Studio uses machined **Warm Obsidian** surfaces separated by whisper-thin translucent hairlines, crisp Title Case typography, and a single signature **Optical Coral** beam accent reserved strictly for focal moments.

### Design Rationale (One-Line Reasons)
- **Why dark mode?** Operators run SYncLaser in dark venues alongside Resolume and BEYOND; low-luminance obsidian chrome prevents screen glare and preserves perceptual contrast of the laser preview.
- **Why Warm Obsidian + Optical Coral?** Warm graphite neutrals eliminate cold robotic sci-fi clichés, while Optical Coral (`#FF6B4A`) anchors SYncLaser's identity without colliding with semantic green (online), amber (armed), or crimson (blackout).
- **Why 3-column studio shell with 3 inspector tabs?** Progressive disclosure eliminates 25-slider walls, keeps 85% daily controls one click away, and gives the interactive warp canvas maximum real estate.
- **Why Segoe UI + Consolas?** Native DirectWrite ClearType rendering guarantees zero font pop-in (FOUT), crisp subpixel legibility at 100%–200% DPI, and strict tabular numeric alignment for real-time telemetry.

---

## 2. Color Palette & Semantic Roles

All colors map to tokens in `src/desktop_app/studio_theme.hpp`. No arbitrary hex values are permitted in widget code.

### Surfaces (60% — Warm Obsidian Hierarchy)
| Descriptive Name | Token | Hex | Functional Role |
| :--- | :--- | :--- | :--- |
| Deep Stage Obsidian | `kBgRoot` | `#0C0D10` | Main window backdrop surrounding the hero viewport |
| Optical Projection Well | `kBgCanvasWell` | `#07080A` | Pure dark matte well behind the 16:9 laser preview |
| Studio Panel Slate | `kBgPanel` | `#121318` | Top header, left mode rail, right inspector, bottom status strip |
| Elevated Card Graphite | `kBgCard` | `#171920` | Soft grouped control cards, segmented control wells, status pills |
| Machined Control Well | `kBgControl` | `#1E212B` | Default buttons, inactive zone cells, active mode rail pill |
| Track Graphite | `kBgTrack` | `#232732` | Slider and pill-toggle recessed tracks |
| Hover Elevation | `kBgHover` | `#262A36` | Hover state for controls; active neutral pill in segmented controls & overlays |
| Pressed Elevation | `kBgActive` | `#2E3342` | Active press feedback state |

### Hairline Borders & Machined Highlights
| Descriptive Name | Token | Value | Functional Role |
| :--- | :--- | :--- | :--- |
| Subtle Hairline | `kBorderSubtle` | `#FFFFFF` at `6%` alpha | Panel dividers, card outlines, quiet pill contours |
| Default Hairline | `kBorder` | `#FFFFFF` at `9%` alpha | Standard buttons, viewport frame, elevated active pills |
| Strong Hairline | `kBorderStrong` | `#FFFFFF` at `16%` alpha | Hover borders, floating popovers, tooltip borders |
| Top Specular Rim | `kHighlightTop` | `#FFFFFF` at `5%` alpha | 1px top inner highlight on elevated pills and floating overlays |

### Typography (30% — WCAG AA Verified on `#121318` & `#171920`)
| Descriptive Name | Token | Hex | Contrast on `#171920` | Functional Role |
| :--- | :--- | :--- | :--- | :--- |
| Crisp Alabaster | `kTextPrimary` | `#F2F3F5` | ~15.8:1 (AAA) | Card titles, active tabs, numeric readouts, primary button labels |
| Balanced Silver | `kTextSecondary` | `#A8B0BE` | ~7.6:1 (AAA) | Control labels, inactive tabs, secondary descriptions |
| Accessible Slate | `kTextMuted` | `#858D9D` | ~5.0:1 (AA) | Metadata captions, hotkey hints, empty states, quiet stage hints |

### Signature Brand Accent (10% — Optical Coral, Strictly Budgeted)
| Descriptive Name | Token | Value | Functional Role |
| :--- | :--- | :--- | :--- |
| Optical Coral | `kAccent` | `#FF6B4A` | Brand prism beam, active mode icon, slider fill, active toggle track, primary CTA (`Fire Sweep`), active target zones |
| Optical Coral Hover | `kAccentHover` | `#FF8164` | Hover/drag state for primary CTA and active slider fill |
| Warm Refraction Core | `kAccentBright` | `#FFA088` | Prism center dot, active drag value text |
| Coral Soft Tint | `kAccentTintA` | `#FF6B4A` at `13%` alpha | Active target zone cell fill, hover halo on slider thumb & warp pins |

> **Accent Budget Rule:** Secondary canvas overlay toggles (`Warp`, `Grid`, `Blanking`, `Dwell`, `Regions`) and test pattern selectors MUST use calm neutral elevated pills (`#262A36`) with a subtle active dot—never bright Coral fills—so focal hierarchy stays uncluttered.

### Restrained Semantic Signals (Real Hardware / Safety State Only)
| Descriptive Name | Token | Hex | Functional Role |
| :--- | :--- | :--- | :--- |
| Signal Emerald | `kEmerald` | `#22C55E` | Online connection dot (`Resolume`, `BEYOND`), healthy live output |
| Caution Amber | `kAmber` | `#F59E0B` | `Armed` laser gate, dwell hotspots, static beam guard active, scanner load warning (`>95%`) |
| Panic Crimson | `kCrimson` | `#EF4444` | `Blackout` emergency state, hardware/IPC errors, severe scanner overload (`>120%`) |
| Soft Crimson Text | `kCrimsonSoft` | `#FCA5A5` | Rest-state `Blackout` pill label on dark crimson tint |

---

## 3. Typography Rules

- **Primary UI Font:** `Segoe UI` (ClearType DirectWrite).
  - Brand Wordmark (`ui_brand`): `14.5pt` SemiBold (`SYncLaser`, uniform color, zero glow).
  - Card Heading (`ui_card`): `13.0pt` SemiBold, Title Case.
  - Control Label / Tab (`ui_semibold`): `12.0pt` SemiBold, Title Case.
  - Body / Row Label (`ui_regular`): `12.5pt` Regular, Title Case / Sentence Case.
  - Secondary / Caption (`ui_small`): `11.5pt` Regular.
- **Tabular Data Font:** `Consolas` (strictly for numeric values, coordinates, and diagnostics logs—never for decorative eyebrows or headings).
  - Numeric Readout (`mono` / `mono_right`): `11.0pt` Regular.
  - Compact Telemetry / Logs (`mono_small`): `10.5pt` Regular.
- **Copywriting Rules:**
  - Zero ALL-CAPS section headers or robotic telemetry codes.
  - Zero em dashes (`—`) in UI strings (use spaces, middots `·`, or parentheses).
  - Plain-language status & error copy with actionable recovery paths.

---

## 4. Component Stylings & Concentric Geometry

- **Concentric Corner Radii:**
  - Cards & Popovers: `10px` (`kRadiusCard`)
  - Segmented Wells & Mode Rows: `8px` (`kRadiusMd`)
  - Standard Buttons & Zone Cells: `6px` (`kRadiusSm`)
  - Nested Active Segment Pill (`8px - 3px pad`): `5px` (`kRadiusInner`)
  - Status & Safety Pills, Switches, Micro-Toasts: `14px` (`kRadiusPill`)
- **Brand Mark:** `22×22` DIPs native Direct2D chamfered diamond prism (`1.45px` `#F2F3F5`) pierced by one diagonal Optical Coral beam (`1.85px` `#FF6B4A`) and `2.5px` `#FFA088` core dot.
- **Mode Icons:** Custom `16×16` DIPs geometric Direct2D stroke icons (`1.45px` unified stroke weight) for all 8 modes. Active mode uses an elevated `#1E212B` pill + Coral icon + `#F2F3F5` SemiBold label (no decorative left color stripe).
- **Sliders:** `4px` rounded recessed track (`#232732`), Coral progress fill, `12px` circular `#F2F3F5` thumb with `#0C0D10` ring. Hover/drag smoothly blooms a soft Coral halo (`r=10.5px`). Supports drag, `Shift`-fine drag, and double-click reset.
- **Pill Toggles:** `36×20px` full pill with `14px` `#FFFFFF` circular knob that slides smoothly on state change.
- **Floating Micro-Toast:** Bottom-center overlay pill (`#1A1D26`, `r=14px`, `kBorderStrong`, semantic dot + 1-line confirmation) for `Save Preset`, `Reset Warp`, `Armed/Standby`, `Blackout`, and `Reconnect BEYOND`. Never causes layout shift.
- **Tooltips:** Hover-intent delay (`350ms` initial, `0ms` for immediate peer scanning), floating dark pill (`#1A1D26`, `r=6px`, `kBorderStrong`).

---

## 5. Layout Principles, Live-Show Ergonomics & Motion Performance

- **Spatial Rhythm:** 4px/8px grid. Top Header `52px` (fixed), Left Mode Rail `204px` (fixed), Right Inspector `320px` (fixed), Bottom Status Strip `32px` (fixed, expandable to `180px` Diagnostics Log Drawer). Card internal padding `14px`, card vertical gap `12px`.
- **One Term Per Concept:** Canvas view selector uses `Composite | Laser | Mask | Calib`; canvas overlay pills use `Warp | Guides | Blanking | Dwell | Regions | Reset` (zero duplicate `Grid` labels).
- **Live-Show Ergonomics:**
  - **Fearless Undo / Redo (`Ctrl+Z` / `Ctrl+Y` / `Ctrl+Shift+Z`):** 20-step config undo/redo stack (discrete snapshots before edits, including `Reset Warp`), confirmed via `Undone` / `Redone` micro-toast.
  - **Slider Fine-Tuning:** Drag, `Shift`+drag (5× finer), mouse-wheel while hovering a slider (1% step, or 0.1% with `Shift`, consuming wheel input so the inspector does not scroll), and double-click to reset to default with micro-toast confirmation.
  - **Peripheral Safety Signifier:** Viewport frame shifts to `1.5px` Amber (`#F59E0B`) + subtle `Armed · Live` corner pill when armed, and `1.5px` Crimson (`#EF4444`) + calm centered `Blackout Active · Press Space to Resume` overlay pill during blackout.
  - **Quick Shortcuts Guide (`?` / `F1`):** Dismissible floating popover (`Esc` or outside click) documenting all hotkeys and canvas/slider gestures without cluttering the stage.
  - **Smooth Inspector Scroll:** Damped inspector scroll with slim `4px` rounded scrollbar thumb shown only on overflow.
- **Chrome Stability:** Persistent bars never resize when status messages or telemetry values change; long strings clip cleanly without wrapping.
- **Motion Performance (60 FPS Direct2D, Zero Allocations):**
  - High-frequency actions (canvas drag, mode hotkeys `1–8`, emergency `Space` blackout): `0ms` instant response.
  - Micro-interactions (toggle knob slide, inspector tab indicator slide, slider hover halo, inspector scroll, micro-toast fade): exponential ease-out damping (`1 - exp(-dt * 18.0f)`, ~140ms settle), computed from frame `dt` with zero heap allocations and zero layout thrash.
  - Zero endless pulsing dots or ambient background animations.

---

## 6. Anti-Slop Pre-Ship Quality Gate

Every UI change must pass all checks before shipping:
1. **Zero Slop Clichés:** No neon-cyan chrome, no purple gradients, no emojis, no ALL-CAPS screaming headers, no em dashes, no fake metrics.
2. **Accent Restraint:** Optical Coral used only on brand mark, active mode icon, active sliders/toggles, primary CTA, and active target zones.
3. **WCAG AA Contrast:** All readable text ≥ 4.5:1 on its actual background surface (`kTextMuted >= #858D9D`).
4. **Real States & Recovery:** Every interactive control works; empty states explain next action; offline/error states offer 1-click recovery.
5. **Visual Proof:** Live app compiled, launched, and visually verified across all 3 inspector tabs with zero clipping or overlap.
