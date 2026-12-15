# LaserBridge Reverse Engineering & Feature Inventory

## 1. Executive Summary & Product Mission
**LaserBridge** (`https://laserbridge.net/` and `https://laserbridge.net/docs`) is a professional live-event production solution that bridges **Resolume Arena / Avenue** (v7+) and **Pangolin BEYOND**. It solves the long-standing industry problem of visual-to-laser synchronization by translating the exact rendered pixel content of Resolume clips into vector laser geometry in real time.

Instead of requiring lighting and laser operators to pre-program a disconnected laser timeline in BEYOND, LaserBridge samples the video clip directly within Resolume's effect chain, runs real-time edge/shape extraction, applies laser scanner physics and aesthetic styling, and streams point streams straight to a designated BEYOND projection zone.

---

## 2. Verified Behavior vs. Inferred Implementation Details

To ensure strict engineering integrity, observable public facts are strictly distinguished from internal implementation inferences:

| Feature / Domain | Verified Public Behavior (Documented & Observable) | Inferred Technical Implementation |
| :--- | :--- | :--- |
| **Plugin Architecture** | Ships as an FFGL 2.1 video effect plugin dropped onto Resolume clips or layers. | C++ OpenGL / GLSL fragment shader performing thresholding/mask generation, reading back or computing contours, and feeding a background thread. |
| **Video Sampling** | Samples the clip at its exact location in the effect chain, preserving prior effect transformations. | Reads input texture via FFGL `ProcessOpenGL` texture coordinates `[0,0]..[1,1]`. |
| **Mask Preview** | `Show Mask` parameter switches the video output from normal clip rendering to the internal binary mask. | Simple shader pass routing the computed binary mask to the output FBO instead of the composited video. |
| **Tempo & Clip Tracking**| Requires Resolume Webserver enabled on port `8080`. Automatically detects clip triggering, tracks BPM, and distinguishes active clips from preview clips. | Polls or opens a WebSocket connection to Resolume's REST API `/api/v1/composition` and inspects `tempo.bpm.value`, clip `connected` state, and trigger changes. |
| **Pangolin Integration**| Streams laser geometry directly into BEYOND projection zones (zones 1–32). Leaves all safety zones, blackout, and physical E-Stops inside BEYOND. | Uses Win32 inter-process communication (`WM_COPYDATA` / Pangolin API) for single-PC, or a companion bridge daemon (`LaserBridge_BeyondDevice.exe`) via TCP/UDP for separate-PC setups. |
| **Fail-Safe Mechanism** | If the Resolume webserver drops, the link "fails open" (laser continues following video without blacking out). | Uses fallback local clocking / internal tempo estimator when network polling times out. |
| **Galvo Physics** | Configurable scan rate (kpps), point spacing, blank dwell, corner dwell, and corner angle. | Classic galvo path post-processing: Douglas-Peucker polygon simplification, dot-product corner angle calculation, repeated coordinate dwelling, and blanked transit vectors. |

---

## 3. Comprehensive Feature Inventory

### 3.1. Core Operational Modes (Mutually Exclusive)
1. **Grid (Calibration Mode)**
   * **Visual Output:** Draws the outer rectangular bounding box `[-1, -1]..[1, 1]`, an internal subdivision grid (e.g. 4x4 or 8x8), and a center crosshair.
   * **Purpose:** Initial physical alignment. Allows the operator to warp the target projection zone in Pangolin BEYOND to match the video wall / projection canvas with sub-pixel precision.
2. **Trace Clip**
   * **Visual Output:** Continuous vector outline tracing of all white regions in the active mask.
   * **Dynamics:** Redraws dynamically as the video clip animates. Point budget is prioritized based on contour area.
3. **Beam Runners**
   * **Visual Output:** High-intensity "hot beams" (concentrated dwell points) racing along the extracted contours.
   * **Dynamics:** Splits the total point budget equally among $N$ active beams. Fewer beams = higher intensity. Eliminates flicker on complex artwork where full tracing would exceed scanner capacity.
4. **Sweep**
   * **Visual Output:** Synchronized laser burning/revealing of clip content across an arbitrary angle.
   * **Dynamics:** Single internal progress state drives both the video mask (shader wipe) and the laser beam concurrently. Supports *Bar* style (line wipe) and *Trace* style (contour boundary wipe), with *Erase* or *Reveal* actions. Includes video bar glow and laser sparks tumbling off the edge.
5. **Trace Bars**
   * **Visual Output:** Scanning bars/slits moving across the canvas; contour outlines are rendered only where they intersect the moving bars.
   * **Directions:** Left, Right, Top, Bottom, or Grid (both axes simultaneously).
6. **Spotlight**
   * **Visual Output:** A roaming circular laser aperture ("searchlight") that wanders across the frame. Video content is visible only within the circle.
   * **Controls:** Spot radius, wander range, speed, orbital vs chaotic randomness, rim glow, and phosphor-like afterglow.
7. **Laser Cannon**
   * **Visual Output:** High-energy laser bolts (dense concentric point rings) bombarding the canvas, blasting holes into a black overlay to reveal the underlying clip.
   * **Controls:** Fire rate (shots/sec), timing chaos, ripple intensity/color, and clip trigger reset.
8. **Trace Reveal**
   * **Visual Output:** Progressive laser pen drawing shapes into view. Starts covered; a laser pen with a fading tail outlines each shape. Once a contour closes, it becomes permanently revealed until re-triggered.

### 3.2. Extraction & Edge Detection Parameters
* **Extract From:** `Luma` (brightness), `Alpha` (transparency channel), `Edges` (Sobel / Laplacian high-pass filter).
* **Threshold:** 0.0 to 1.0 (binary cutoff for mask creation).
* **Color Key:** On/Off toggle.
* **Key Color:** Target hue / RGB value.
* **Key Tolerance:** Angular hue tolerance in degrees (e.g. $\pm 10^\circ$ to $\pm 180^\circ$).
* **Key White:** Specialized toggle for achromatic / white luminance keying.
* **Minimum Shape Size:** Minimum bounding area in pixels to filter out sensor noise and small video compression artifacts.
* **Smoothing:** Polygon simplification threshold (Douglas-Peucker epsilon).
* **Maximum Shapes:** Hard cap on simultaneous contours traced (sorted by descending perimeter/area).
* **Show Mask:** Diagnostic display toggle replacing video output with the live black-and-white mask.

### 3.3. Scanner & Laser Output Controls
* **Zone Selection:** Target BEYOND projection zone (1–32) or custom zone mapping list.
* **Arm Laser:** Master software emission enable switch.
* **Intensity:** 0–100% master brightness multiplier.
* **Color Mode:**
  * `Clip Color`: Sampled RGB color from video texture at each vertex.
  * `Fixed Color`: Operator-selected RGB color.
  * `Fixed White`: 100% RGB white.
* **Scan Rate:** Galvo speed in kpps (typically 8k, 12k, 24k, 30k).
* **Point Spacing:** Max distance between adjacent interpolated laser points along line segments.
* **Corner Angle:** Threshold angle (in degrees) below which extra dwell points are inserted to prevent rounding.
* **Corner Dwell:** Number of stationary dwell points added at sharp vertices.
* **Blank Dwell:** Number of blanked transit points added at the start and end of open or jump vectors.
* **Maximum Points:** Hard ceiling on total points per frame (e.g. 500 to 4000) to protect galvo scanners and maintain frame rate.
* **Video Delay:** Millisecond latency offset ($\pm N$ ms) to align instantaneous laser scanning with video wall / LED processor pipeline delay.

### 3.4. Beat Synchronization & Resolume API
* **BPM Lock Modes:** `Off`, `4 Bars`, `2 Bars`, `1 Bar`, `1/2`, `1/4`, `1/8`, `1/16`.
* **Synchronization Source:** Resolume Webserver REST API & WebSocket endpoint `/api/v1/composition`.
* **Clip State Discrimination:** Reads clip `connected` state to track active live triggers; ignores clips marked merely `selected: true` (preview monitor clicks).
* **Fail-Open Behavior:** Internal time accumulator falls back to local high-resolution clock if the webserver connection drops.

### 3.5. Video Trail & Visual FX
* **Trail Style:** `None`, `Glow`, `Sparks`, `Glow + Sparks`.
* **Trail Amount:** Glow bloom intensity on the video side.
* **Spark Parameters:** Density, Size, Gravity (downward vector acceleration), and Fade (cooling rate).
* **Laser Sparks:** Real vector embers drawn by the laser beam itself at the sweep boundary.

### 3.6. Safety Mechanisms
* **Stationary Beam Suppression (Anti-Hotspot Watchdog):** Automatically detects if galvo mirrors remain within a tight bounding radius ($\Delta r < \epsilon$) while laser emission is active, applying soft attenuation or blanking to protect venue eyes, camera sensors, and scanner galvos.
* **Frame Timeout Blanking:** Automatically blanks laser output if no new valid geometry arrives within a watchdog window ($T > 100\text{ ms}$).
* **Interlock Respect:** Never overrides Pangolin BEYOND's zone boundaries, beam attenuation maps, or physical E-Stop buttons.
* **Video Isolation:** Plugin failures or exceptions are trapped locally; video frame rendering in Resolume is NEVER interrupted or blacked out.
