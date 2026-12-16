#include "FFGLLaserBridge.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

using namespace ffglex;
using namespace laserbridge;

static CFFGLPluginInfo PluginInfo(
    PluginFactory<FFGLLaserBridge>,
    "LSRB",
    "LaserBridge",
    2, 1, 2, 0,
    FF_EFFECT,
    "Resolume to Pangolin BEYOND Real-Time Laser Bridge",
    "LaserBridge"
);

// ============================================================================
// OpenGL 4.1 Synchronized Video-Side Shaders (Zero-Drift with Laser Engine)
// ============================================================================
static const char vertexShaderCode[] = R"(#version 410 core
layout( location = 0 ) in vec4 vPosition;
layout( location = 1 ) in vec2 vUV;

out vec2 uv;

void main()
{
    gl_Position = vPosition;
    uv = vUV;
}
)";

static const char fragmentShaderCode[] = R"(#version 410 core
in vec2 uv;
out vec4 fragColor;

uniform sampler2D inputTexture;
uniform int   analysisPass;
uniform vec2  texelSize;
uniform int   activeMode;     // 0=TraceClip,1=Grid,2=BeamRunners,3=Sweep,4=TraceBars,5=Spotlight,6=LaserCannon,7=TraceReveal
uniform float elapsedTime;

// Image Conditioning & Mask
uniform int   showMask;
uniform float brightness;
uniform float contrast;
uniform int   invertMask;
uniform float threshold;
uniform int   extractMode;    // 0=Luma, 1=Alpha, 2=Edges
uniform int   colorKey;
uniform float keyHue;         // 0..360 deg
uniform float keyTolerance;   // deg
uniform int   keyWhite;

// Sweep & Video Trail
uniform float sweepProgress;
uniform float sweepAngle;
uniform int   sweepAction;    // 0=Erase, 1=Reveal
uniform float sweepBarGlow;
uniform float sweepTrailLen;
uniform int   trailStyle;     // 0=None, 1=Glow, 2=Sparks, 3=Glow+Sparks
uniform float trailAmount;
uniform float sparkDensity;
uniform float sparkSize;
uniform float sparkGravity;
uniform float sparkFade;

// Spotlight
uniform vec2  spotCenter;
uniform float spotRadius;
uniform float spotRimGlow;
uniform float spotAfterglow;
uniform vec3  spotColor;
uniform vec4  spotTrail[8];   // {x, y, radius, alpha}

// Laser Cannon
uniform int   cannonHoleCount;
uniform vec4  cannonHoles[16]; // {x, y, radius, rippleAge}
uniform float cannonRipple;
uniform vec3  cannonRippleColor;

// Trace Reveal
uniform float revealProgress;
uniform int   revealOrder;    // 0=L->R, 1=R->L, 2=T->B, 3=B->T
uniform vec2  revealPen;
uniform float revealTail;

float getLuma(vec3 c) {
    return dot(c, vec3(0.299, 0.587, 0.114));
}

vec3 applyConditioning(vec3 c) {
    return clamp((c - 0.5) * contrast + 0.5 + brightness, 0.0, 1.0);
}

// Returns HSV with H in [0..360], S in [0..1], V in [0..1]
vec3 rgb2hsv(vec3 c) {
    float cMax = max(c.r, max(c.g, c.b));
    float cMin = min(c.r, min(c.g, c.b));
    float d = cMax - cMin;
    float h = 0.0;
    if (d > 1e-5) {
        if (cMax == c.r)      h = 60.0 * mod((c.g - c.b) / d, 6.0);
        else if (cMax == c.g) h = 60.0 * (((c.b - c.r) / d) + 2.0);
        else                  h = 60.0 * (((c.r - c.g) / d) + 4.0);
        if (h < 0.0) h += 360.0;
    }
    float s = (cMax > 1e-5) ? (d / cMax) : 0.0;
    return vec3(h, s, cMax);
}

float hash21(vec2 p) {
    p = fract(p * vec2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return fract(p.x * p.y);
}

float computeMask(vec4 srcColor) {
    vec3 cond = applyConditioning(srcColor.rgb);
    float mask = 0.0;

    if (extractMode == 1) {
        // Alpha channel
        float a = clamp((srcColor.a - 0.5) * contrast + 0.5 + brightness, 0.0, 1.0);
        mask = (a >= threshold) ? 1.0 : 0.0;
    } else if (extractMode == 2) {
        // 3x3 Sobel gradient magnitude on conditioned luma
        vec2 d = max(texelSize, vec2(1.0 / 1920.0, 1.0 / 1080.0));
        float tl = getLuma(applyConditioning(texture(inputTexture, uv + vec2(-d.x,  d.y)).rgb));
        float tc = getLuma(applyConditioning(texture(inputTexture, uv + vec2( 0.0,  d.y)).rgb));
        float tr = getLuma(applyConditioning(texture(inputTexture, uv + vec2( d.x,  d.y)).rgb));
        float ml = getLuma(applyConditioning(texture(inputTexture, uv + vec2(-d.x,  0.0)).rgb));
        float mr = getLuma(applyConditioning(texture(inputTexture, uv + vec2( d.x,  0.0)).rgb));
        float bl = getLuma(applyConditioning(texture(inputTexture, uv + vec2(-d.x, -d.y)).rgb));
        float bc = getLuma(applyConditioning(texture(inputTexture, uv + vec2( 0.0, -d.y)).rgb));
        float br = getLuma(applyConditioning(texture(inputTexture, uv + vec2( d.x, -d.y)).rgb));

        float gx = -tl - 2.0 * ml - bl + tr + 2.0 * mr + br;
        float gy = -tl - 2.0 * tc - tr + bl + 2.0 * bc + br;
        float edgeMag = clamp(length(vec2(gx, gy)) * 0.5, 0.0, 1.0);
        mask = (edgeMag >= threshold) ? 1.0 : 0.0;
    } else {
        // Luma / Key White / HSV Color Key
        float luma = getLuma(cond);
        if (colorKey == 1) {
            vec3 hsv = rgb2hsv(cond);
            float dh = abs(hsv.x - keyHue);
            dh = min(dh, 360.0 - dh);
            // Saturation & value guard prevents near-black/gray pixels false-matching Hue 0
            bool hueMatch = (hsv.y >= 0.15 && hsv.z >= 0.12 && dh <= keyTolerance);
            bool whiteMatch = false;
            if (keyWhite == 1) {
                float maxC = max(cond.r, max(cond.g, cond.b));
                float minC = min(cond.r, min(cond.g, cond.b));
                whiteMatch = (luma >= threshold && (maxC - minC) <= 0.18);
            }
            mask = (hueMatch || whiteMatch) ? 1.0 : 0.0;
        } else if (keyWhite == 1) {
            float maxC = max(cond.r, max(cond.g, cond.b));
            float minC = min(cond.r, min(cond.g, cond.b));
            mask = (luma >= threshold && (maxC - minC) <= 0.18) ? 1.0 : 0.0;
        } else {
            mask = (luma >= threshold) ? 1.0 : 0.0;
        }
    }

    if (invertMask == 1) {
        mask = 1.0 - mask;
    }
    return mask;
}

void main()
{
    vec4 srcColor = texture(inputTexture, uv);

    // Raw unmodified passthrough for downscaled FBO analysis capture
    if (analysisPass == 1) {
        fragColor = srcColor;
        return;
    }

    vec2 centered = uv * 2.0 - 1.0;

    // 1. Show Mask diagnostic preview (includes Conditioning, Color Key, Sobel Edges, Invert)
    if (showMask == 1) {
        float mask = computeMask(srcColor);
        if (activeMode == 3) {
            float rad = sweepAngle * 0.0174532925;
            vec2 dir = vec2(cos(rad), sin(rad));
            float proj = dot(centered, dir);
            float halfExtent = abs(dir.x) + abs(dir.y);
            float plane = -halfExtent + 2.0 * halfExtent * sweepProgress;
            bool visible = (sweepAction == 1) ? (proj <= plane) : (proj >= plane);
            if (!visible) mask = 0.0;
        }
        fragColor = vec4(vec3(mask), 1.0);
        return;
    }

    vec4 outColor = srcColor;

    // 2. Mode 1: Grid — crisp calibration grid overlay matching laser coordinates [-1..+1]
    if (activeMode == 1) {
        vec2 gridPos = (centered + 1.0) * 4.0; // 8x8 cells
        vec2 cellDist = abs(fract(gridPos - 0.5) - 0.5) / max(fwidth(gridPos), vec2(0.002));
        float minorLine = 1.0 - min(min(cellDist.x, cellDist.y), 1.0);

        float borderDist = min(1.0 - abs(centered.x), 1.0 - abs(centered.y));
        float outerFrame = 1.0 - smoothstep(0.0, 0.012, borderDist);

        float crossH = (abs(centered.y) < 0.006 && abs(centered.x) < 0.16) ? 1.0 : 0.0;
        float crossV = (abs(centered.x) < 0.006 && abs(centered.y) < 0.16) ? 1.0 : 0.0;
        float crosshair = max(crossH, crossV);

        vec3 gridTint = vec3(0.15, 0.85, 1.0) * minorLine * 0.35
                      + vec3(0.20, 1.00, 0.80) * outerFrame * 0.85
                      + vec3(1.00, 0.80, 0.25) * crosshair * 0.90;
        outColor.rgb = clamp(outColor.rgb * 0.72 + gridTint, 0.0, 1.0);
    }
    // 3. Mode 3: Sweep — wipe plane + Bar Glow + Trail Glow + procedural Sparks
    else if (activeMode == 3) {
        float rad = sweepAngle * 0.0174532925;
        vec2 dir = vec2(cos(rad), sin(rad));
        vec2 perp = vec2(-dir.y, dir.x);
        float proj = dot(centered, dir);
        float along = dot(centered, perp);
        float halfExtent = abs(dir.x) + abs(dir.y);
        float plane = -halfExtent + 2.0 * halfExtent * sweepProgress;

        bool visible = (sweepAction == 1) ? (proj <= plane) : (proj >= plane);
        if (!visible) {
            outColor.rgb = vec3(0.0);
        }

        float distToPlane = abs(proj - plane);
        float behind = (plane - proj); // positive behind the advancing sweep bar

        // Crisp glowing laser bar edge
        float barCore = exp(-distToPlane * 90.0);
        float barHalo = exp(-distToPlane * 18.0);
        vec3 glowRgb = vec3(0.45, 0.90, 1.0) * (barCore * 1.15 + barHalo * 0.45) * sweepBarGlow;

        // Video Trail Glow behind sweep edge
        if ((trailStyle == 1 || trailStyle == 3) && behind >= 0.0 && sweepTrailLen > 0.001) {
            float tLen = max(0.04, sweepTrailLen * 0.95);
            float trailFade = clamp(1.0 - behind / tLen, 0.0, 1.0);
            trailFade = trailFade * trailFade;
            glowRgb += vec3(1.0, 0.55, 0.15) * trailFade * trailAmount * 0.85;
        }

        // Procedural tumbling sparks along & behind sweep edge
        if ((trailStyle == 2 || trailStyle == 3) && behind >= -0.02 && behind <= max(0.08, sweepTrailLen * 1.1)) {
            float cellScale = mix(10.0, 42.0, sparkDensity);
            vec2 sparkCoord = vec2(along * cellScale, (behind - elapsedTime * sparkGravity * 0.25) * cellScale);
            vec2 cellId = floor(sparkCoord);
            vec2 cellUv = fract(sparkCoord) - 0.5;
            float rnd = hash21(cellId + floor(elapsedTime * 12.0) * 0.13);
            if (rnd > (1.0 - 0.55 * sparkDensity)) {
                vec2 jitter = vec2(hash21(cellId + 3.7) - 0.5, hash21(cellId + 9.1) - 0.5) * 0.6;
                float d = length(cellUv - jitter);
                float sz = max(0.04, sparkSize * 8.0);
                float life = clamp(1.0 - behind / max(0.05, sweepTrailLen * (1.2 - 0.4 * sparkFade)), 0.0, 1.0);
                float ember = smoothstep(sz, 0.0, d) * life * trailAmount;
                glowRgb += vec3(1.0, 0.72, 0.22) * ember * 1.4;
            }
        }

        outColor.rgb = clamp(outColor.rgb + glowRgb, 0.0, 1.0);
    }
    // 4. Mode 5: Spotlight — circular aperture + phosphor afterglow trail + glowing rim
    else if (activeMode == 5) {
        float r = max(0.05, spotRadius);
        float d = length(centered - spotCenter);
        float aperture = 1.0 - smoothstep(r - 0.02, r + 0.015, d);

        // Cooling phosphor afterglow trail from recent spotlight positions
        float trailVis = 0.0;
        if (spotAfterglow > 0.01) {
            for (int i = 0; i < 8; ++i) {
                vec4 tr = spotTrail[i];
                if (tr.w > 0.001) {
                    float td = length(centered - tr.xy);
                    float ta = (1.0 - smoothstep(tr.z * 0.6, tr.z, td)) * tr.w;
                    trailVis = max(trailVis, ta);
                }
            }
        }

        float totalMask = clamp(max(aperture, trailVis * 0.65), 0.0, 1.0);
        vec3 baseCol = outColor.rgb * totalMask;

        // Crisp glowing ring exactly where the laser circle rides
        float rimDist = abs(d - r);
        float rim = exp(-rimDist * 65.0) * spotRimGlow;
        vec3 rimTint = spotColor * rim * 1.25;

        // Subtle phosphor tint on cooling trail outside live aperture
        float trailOnly = clamp(trailVis - aperture, 0.0, 1.0);
        vec3 trailTint = spotColor * trailOnly * 0.25;

        outColor.rgb = clamp(baseCol + rimTint + trailTint, 0.0, 1.0);
    }
    // 5. Mode 6: Laser Cannon — black cover + blasted circular holes + expanding ripple rings
    else if (activeMode == 6) {
        float holeVis = 0.0;
        vec3 rippleGlow = vec3(0.0);

        int n = clamp(cannonHoleCount, 0, 16);
        for (int i = 0; i < n; ++i) {
            vec4 h = cannonHoles[i]; // {x, y, radius, rippleAge}
            if (h.z > 0.001) {
                float d = length(centered - h.xy);
                float hole = 1.0 - smoothstep(h.z - 0.025, h.z + 0.015, d);
                holeVis = max(holeVis, hole);

                // Expanding energy shockwave ring on impact
                float age = clamp(h.w, 0.0, 1.0);
                if (age < 0.99 && cannonRipple > 0.001) {
                    float ringR = h.z * (0.85 + 1.15 * age);
                    float ringDist = abs(d - ringR);
                    float ring = exp(-ringDist * 55.0) * (1.0 - age) * cannonRipple;
                    float flash = exp(-d * 10.0) * max(0.0, 1.0 - age * 4.0) * cannonRipple;
                    rippleGlow += cannonRippleColor * (ring * 1.2 + flash * 0.8);
                }
            }
        }

        outColor.rgb = clamp(outColor.rgb * holeVis + rippleGlow, 0.0, 1.0);
    }
    // 6. Mode 7: Trace Reveal — progressive directional reveal wipe + hot laser pen dot
    else if (activeMode == 7) {
        float coord = 0.0;
        if (revealOrder == 0)      coord = uv.x;          // Left to Right
        else if (revealOrder == 1) coord = 1.0 - uv.x;    // Right to Left
        else if (revealOrder == 2) coord = 1.0 - uv.y;    // Top to Bottom
        else                       coord = uv.y;          // Bottom to Top

        float revealed = 1.0 - smoothstep(revealProgress - 0.025, revealProgress + 0.005, coord);
        float edgeGlow = exp(-abs(coord - revealProgress) * 60.0) * (0.25 + 0.75 * revealTail);

        // Hot laser pen glow synced to pen coordinates
        float penDist = length(centered - revealPen);
        float penGlow = exp(-penDist * 26.0) * (0.45 + 0.85 * revealTail);

        outColor.rgb = clamp(outColor.rgb * revealed
                             + vec3(0.35, 0.90, 1.0) * edgeGlow * 0.35
                             + vec3(1.0, 0.95, 0.85) * penGlow, 0.0, 1.0);
    }

    fragColor = outColor;
}
)";

// ============================================================================
// Construction & Destruction
// ============================================================================
FFGLLaserBridge::FFGLLaserBridge()
    : m_glInitialized(false)
{
    m_displayString[0] = '\0';
    for (auto& p : m_params) {
        p.store(0.0f, std::memory_order_relaxed);
    }

    // Preallocate zero-alloc triple-buffered pixel slots
    for (auto& buf : m_pixelBuffers) {
        buf.resize(kAnalysisBytes, 0);
    }

    SetMinInputs(1);
    SetMaxInputs(1);
    SetTimeSupported(true);

    initParameters();
    updateConfigFromParams();

    // NOTE: Do NOT open BEYONDIO.dll, sockets, or worker threads in constructor!
    // FFGL hosts instantiate a long-lived prototype object for metadata queries
    // without calling InitGL(). All runtime I/O starts in InitGL() and shuts
    // down cleanly in DeInitGL().
}

FFGLLaserBridge::~FFGLLaserBridge() {
    stopWorkerAndAdapters();
}

// ============================================================================
// Parameter Registration (FFGL 2.2 Groups, Option Dropdowns & Fail-Closed Defaults)
// ============================================================================
void FFGLLaserBridge::registerBeatSyncOption(unsigned int paramId, const char* name, const char* group) {
    static const char* kBeatNames[8] = {
        "Off", "4 Bars", "2 Bars", "1 Bar", "1/2", "1/4", "1/8", "1/16"
    };
    SetOptionParamInfo(paramId, name, 8, 0.0f);
    for (unsigned int i = 0; i < 8; ++i) {
        SetParamElementInfo(paramId, i, kBeatNames[i], static_cast<float>(i) / 7.0f);
    }
    SetParamGroup(paramId, group);
}

void FFGLLaserBridge::initParameters() {
    auto setDefault = [this](unsigned int idx, float val) {
        m_params[idx].store(val, std::memory_order_relaxed);
    };

    // ------------------------------------------------------------------------
    // Group 1: Output & Scanner (FAIL-CLOSED DEFAULTS!)
    // ------------------------------------------------------------------------
    setDefault(PARAM_MODE, 0.0f);                                // Trace Clip
    setDefault(PARAM_ZONE, 0.0f);                                // Zone 1
    setDefault(PARAM_ARM_LASER, 0.0f);                           // FAIL-CLOSED: OFF
    setDefault(PARAM_BLACKOUT, 0.0f);                            // OFF
    setDefault(PARAM_STATIC_GUARD, 1.0f);                        // FAIL-SAFE: ON
    setDefault(PARAM_INTENSITY, 1.0f);                           // 100%
    setDefault(PARAM_COLOR_MODE, 0.0f);                          // Clip
    setDefault(PARAM_FIXED_COLOR_HUE, 0.42f);                    // Emerald/Cyan
    setDefault(PARAM_SCAN_RATE, (30.0f - 8.0f) / 32.0f);         // 30 kpps
    setDefault(PARAM_POINT_SPACING, 0.30f);                      // 0.0335
    setDefault(PARAM_CORNER_ANGLE, (45.0f - 10.0f) / 80.0f);     // 45 deg
    setDefault(PARAM_CORNER_DWELL, 4.0f / 16.0f);                // 4 pts
    setDefault(PARAM_BLANK_DWELL, 4.0f / 16.0f);                 // 4 pts
    setDefault(PARAM_MAX_POINTS, (1500.0f - 100.0f) / 3900.0f);  // 1500 pts
    setDefault(PARAM_VIDEO_DELAY, 0.0f);                         // 0 ms

    // ------------------------------------------------------------------------
    // Group 2: Image & Mask
    // ------------------------------------------------------------------------
    setDefault(PARAM_BRIGHTNESS, 0.5f);                          // 0.0 (-1..+1)
    setDefault(PARAM_CONTRAST, 1.0f / 3.0f);                     // 1.0 (0..3)
    setDefault(PARAM_INVERT_MASK, 0.0f);                         // OFF
    setDefault(PARAM_EXTRACT_FROM, 0.0f);                        // Luma
    setDefault(PARAM_THRESHOLD, 0.25f);                          // 25%
    setDefault(PARAM_COLOR_KEY, 0.0f);                           // OFF
    setDefault(PARAM_KEY_HUE, 120.0f / 360.0f);                  // Green (120 deg)
    setDefault(PARAM_KEY_TOLERANCE, (30.0f - 5.0f) / 175.0f);    // 30 deg
    setDefault(PARAM_KEY_WHITE, 0.0f);                           // OFF
    setDefault(PARAM_MIN_SHAPE_SIZE, 0.05f);
    setDefault(PARAM_SMOOTHING, 0.05f);
    setDefault(PARAM_MAX_SHAPES, (8.0f - 1.0f) / 63.0f);         // 8 shapes
    setDefault(PARAM_SHOW_MASK, 0.0f);                           // OFF

    // ------------------------------------------------------------------------
    // Group 3: Geometry
    // ------------------------------------------------------------------------
    setDefault(PARAM_POS_X, 0.5f);                               // 0.0
    setDefault(PARAM_POS_Y, 0.5f);                               // 0.0
    setDefault(PARAM_SCALE_X, (1.0f - 0.1f) / 1.9f);             // 1.0
    setDefault(PARAM_SCALE_Y, (1.0f - 0.1f) / 1.9f);             // 1.0
    setDefault(PARAM_ROTATION, 0.5f);                            // 0 deg
    setDefault(PARAM_FLIP_X, 0.0f);                              // OFF
    setDefault(PARAM_FLIP_Y, 0.0f);                              // OFF

    // ------------------------------------------------------------------------
    // Group 4: Beam Runners
    // ------------------------------------------------------------------------
    setDefault(PARAM_RUNNER_COUNT, (4.0f - 1.0f) / 31.0f);       // 4 beams
    setDefault(PARAM_RUNNER_DIRECTION, 0.0f);                    // Free Run
    setDefault(PARAM_RUNNER_SPEED, (1.0f - 0.1f) / 4.9f);        // 1.0x
    setDefault(PARAM_RUNNER_TAIL, 0.35f);                        // 35%
    setDefault(PARAM_RUNNER_SPREAD, 0.20f);                      // 20%
    setDefault(PARAM_RUNNER_SYNC, 0.0f);                         // Off

    // ------------------------------------------------------------------------
    // Group 5: Sweep
    // ------------------------------------------------------------------------
    setDefault(PARAM_SWEEP_ACTION, 0.0f);                        // Erase
    setDefault(PARAM_SWEEP_STYLE, 0.0f);                         // Bar
    setDefault(PARAM_SWEEP_TIME, (2.0f - 0.3f) / 11.7f);         // 2.0s
    setDefault(PARAM_SWEEP_ANGLE, 0.0f);                         // 0 deg
    setDefault(PARAM_SWEEP_AUTO, 1.0f);                          // ON
    setDefault(PARAM_SWEEP_TRAIL_LEN, 0.20f);                    // 20%
    setDefault(PARAM_SWEEP_BAR_GLOW, 0.50f);                     // 50%
    setDefault(PARAM_SWEEP_SPARKS, 0.0f);                        // 0 sparks
    setDefault(PARAM_FIRE_SWEEP, 0.0f);                          // Event trigger
    setDefault(PARAM_SWEEP_SYNC, 0.0f);                          // Off

    // ------------------------------------------------------------------------
    // Group 6: Video Trail
    // ------------------------------------------------------------------------
    setDefault(PARAM_TRAIL_STYLE, 0.0f);                         // None
    setDefault(PARAM_TRAIL_AMOUNT, 0.50f);
    setDefault(PARAM_SPARK_DENSITY, 0.50f);
    setDefault(PARAM_SPARK_SIZE, 0.25f);
    setDefault(PARAM_SPARK_GRAVITY, 0.40f);
    setDefault(PARAM_SPARK_FADE, 0.40f);

    // ------------------------------------------------------------------------
    // Group 7: Trace Bars
    // ------------------------------------------------------------------------
    setDefault(PARAM_BARS_DIRECTION, 0.0f);                      // Left
    setDefault(PARAM_BAR_WIDTH, (0.10f - 0.02f) / 0.48f);
    setDefault(PARAM_BAR_GAP, (0.20f - 0.02f) / 0.48f);
    setDefault(PARAM_BAR_SPEED, (1.0f - 0.1f) / 4.9f);
    setDefault(PARAM_BARS_SYNC, 0.0f);

    // ------------------------------------------------------------------------
    // Group 8: Spotlight
    // ------------------------------------------------------------------------
    setDefault(PARAM_SPOT_SIZE, (0.25f - 0.05f) / 0.70f);
    setDefault(PARAM_SPOT_RANGE, 0.60f);
    setDefault(PARAM_SPOT_SPEED, (1.0f - 0.1f) / 4.9f);
    setDefault(PARAM_SPOT_CHAOS, 0.30f);
    setDefault(PARAM_SPOT_AFTERGLOW, 0.50f / 3.0f);              // 0.5s
    setDefault(PARAM_SPOT_RIM_GLOW, 0.60f);
    setDefault(PARAM_SPOT_WHITE, 1.0f);                          // ON
    setDefault(PARAM_SPOT_HUE, 0.54f);                           // Cyan
    setDefault(PARAM_SPOT_SYNC, 0.0f);

    // ------------------------------------------------------------------------
    // Group 9: Laser Cannon
    // ------------------------------------------------------------------------
    setDefault(PARAM_CANNON_RATE, (4.0f - 0.5f) / 15.5f);        // 4.0/s
    setDefault(PARAM_CANNON_CHAOS, 0.20f);
    setDefault(PARAM_CANNON_HIT_COUNT, (16.0f - 1.0f) / 63.0f);  // 16 hits
    setDefault(PARAM_CANNON_RIPPLE, 0.60f);
    setDefault(PARAM_CANNON_RIPPLE_HUE, 0.54f);                  // Cyan
    setDefault(PARAM_CANNON_SYNC, 0.0f);

    // ------------------------------------------------------------------------
    // Group 10: Trace Reveal
    // ------------------------------------------------------------------------
    setDefault(PARAM_REVEAL_ORDER, 0.0f);                        // Left to Right
    setDefault(PARAM_REVEAL_SPEED, (1.0f - 0.1f) / 4.9f);
    setDefault(PARAM_REVEAL_TAIL, 0.25f);
    setDefault(PARAM_REVEAL_SYNC, 0.0f);

    // ========================================================================
    // Register FFGL 2.2 Parameter Metadata & Groups
    // ========================================================================
    const char* kGrpOut = "Output & Scanner";
    {
        static const char* kModeNames[8] = {
            "Trace Clip", "Grid", "Beam Runners", "Sweep",
            "Trace Bars", "Spotlight", "Laser Cannon", "Trace Reveal"
        };
        SetOptionParamInfo(PARAM_MODE, "Mode", 8, 0.0f);
        for (unsigned int i = 0; i < 8; ++i) {
            SetParamElementInfo(PARAM_MODE, i, kModeNames[i], static_cast<float>(i) / 7.0f);
        }
        SetParamGroup(PARAM_MODE, kGrpOut);
    }
    SetParamInfof(PARAM_ZONE, "Zone", FF_TYPE_STANDARD);             SetParamGroup(PARAM_ZONE, kGrpOut);
    SetParamInfof(PARAM_ARM_LASER, "Arm Laser", FF_TYPE_BOOLEAN);    SetParamGroup(PARAM_ARM_LASER, kGrpOut);
    SetParamInfof(PARAM_BLACKOUT, "Blackout", FF_TYPE_BOOLEAN);      SetParamGroup(PARAM_BLACKOUT, kGrpOut);
    SetParamInfof(PARAM_STATIC_GUARD, "Static Guard", FF_TYPE_BOOLEAN); SetParamGroup(PARAM_STATIC_GUARD, kGrpOut);
    SetParamInfof(PARAM_INTENSITY, "Intensity", FF_TYPE_STANDARD);   SetParamGroup(PARAM_INTENSITY, kGrpOut);
    {
        SetOptionParamInfo(PARAM_COLOR_MODE, "Color Mode", 3, 0.0f);
        SetParamElementInfo(PARAM_COLOR_MODE, 0, "Clip", 0.0f);
        SetParamElementInfo(PARAM_COLOR_MODE, 1, "Fixed White", 0.5f);
        SetParamElementInfo(PARAM_COLOR_MODE, 2, "Fixed Color", 1.0f);
        SetParamGroup(PARAM_COLOR_MODE, kGrpOut);
    }
    SetParamInfof(PARAM_FIXED_COLOR_HUE, "Fixed Hue", FF_TYPE_HUE);  SetParamGroup(PARAM_FIXED_COLOR_HUE, kGrpOut);
    SetParamInfof(PARAM_SCAN_RATE, "Scan Rate", FF_TYPE_STANDARD);   SetParamGroup(PARAM_SCAN_RATE, kGrpOut);
    SetParamInfof(PARAM_POINT_SPACING, "Point Space", FF_TYPE_STANDARD); SetParamGroup(PARAM_POINT_SPACING, kGrpOut);
    SetParamInfof(PARAM_CORNER_ANGLE, "Corner Angle", FF_TYPE_STANDARD); SetParamGroup(PARAM_CORNER_ANGLE, kGrpOut);
    SetParamInfof(PARAM_CORNER_DWELL, "Corner Dwell", FF_TYPE_STANDARD); SetParamGroup(PARAM_CORNER_DWELL, kGrpOut);
    SetParamInfof(PARAM_BLANK_DWELL, "Blank Dwell", FF_TYPE_STANDARD);   SetParamGroup(PARAM_BLANK_DWELL, kGrpOut);
    SetParamInfof(PARAM_MAX_POINTS, "Max Points", FF_TYPE_STANDARD);     SetParamGroup(PARAM_MAX_POINTS, kGrpOut);
    SetParamInfof(PARAM_VIDEO_DELAY, "Video Delay", FF_TYPE_STANDARD);   SetParamGroup(PARAM_VIDEO_DELAY, kGrpOut);

    const char* kGrpMask = "Image & Mask";
    SetParamInfof(PARAM_BRIGHTNESS, "Brightness", FF_TYPE_STANDARD); SetParamGroup(PARAM_BRIGHTNESS, kGrpMask);
    SetParamInfof(PARAM_CONTRAST, "Contrast", FF_TYPE_STANDARD);     SetParamGroup(PARAM_CONTRAST, kGrpMask);
    SetParamInfof(PARAM_INVERT_MASK, "Invert Mask", FF_TYPE_BOOLEAN); SetParamGroup(PARAM_INVERT_MASK, kGrpMask);
    {
        SetOptionParamInfo(PARAM_EXTRACT_FROM, "Extract From", 3, 0.0f);
        SetParamElementInfo(PARAM_EXTRACT_FROM, 0, "Luma", 0.0f);
        SetParamElementInfo(PARAM_EXTRACT_FROM, 1, "Alpha", 0.5f);
        SetParamElementInfo(PARAM_EXTRACT_FROM, 2, "Edges", 1.0f);
        SetParamGroup(PARAM_EXTRACT_FROM, kGrpMask);
    }
    SetParamInfof(PARAM_THRESHOLD, "Threshold", FF_TYPE_STANDARD);   SetParamGroup(PARAM_THRESHOLD, kGrpMask);
    SetParamInfof(PARAM_COLOR_KEY, "Color Key", FF_TYPE_BOOLEAN);    SetParamGroup(PARAM_COLOR_KEY, kGrpMask);
    SetParamInfof(PARAM_KEY_HUE, "Key Hue", FF_TYPE_HUE);            SetParamGroup(PARAM_KEY_HUE, kGrpMask);
    SetParamInfof(PARAM_KEY_TOLERANCE, "Key Toler.", FF_TYPE_STANDARD); SetParamGroup(PARAM_KEY_TOLERANCE, kGrpMask);
    SetParamInfof(PARAM_KEY_WHITE, "Key White", FF_TYPE_BOOLEAN);    SetParamGroup(PARAM_KEY_WHITE, kGrpMask);
    SetParamInfof(PARAM_MIN_SHAPE_SIZE, "Min Size", FF_TYPE_STANDARD); SetParamGroup(PARAM_MIN_SHAPE_SIZE, kGrpMask);
    SetParamInfof(PARAM_SMOOTHING, "Smoothing", FF_TYPE_STANDARD);   SetParamGroup(PARAM_SMOOTHING, kGrpMask);
    SetParamInfof(PARAM_MAX_SHAPES, "Max Shapes", FF_TYPE_STANDARD); SetParamGroup(PARAM_MAX_SHAPES, kGrpMask);
    SetParamInfof(PARAM_SHOW_MASK, "Show Mask", FF_TYPE_BOOLEAN);    SetParamGroup(PARAM_SHOW_MASK, kGrpMask);

    const char* kGrpGeo = "Geometry";
    SetParamInfof(PARAM_POS_X, "Pos X", FF_TYPE_STANDARD);           SetParamGroup(PARAM_POS_X, kGrpGeo);
    SetParamInfof(PARAM_POS_Y, "Pos Y", FF_TYPE_STANDARD);           SetParamGroup(PARAM_POS_Y, kGrpGeo);
    SetParamInfof(PARAM_SCALE_X, "Scale X", FF_TYPE_STANDARD);       SetParamGroup(PARAM_SCALE_X, kGrpGeo);
    SetParamInfof(PARAM_SCALE_Y, "Scale Y", FF_TYPE_STANDARD);       SetParamGroup(PARAM_SCALE_Y, kGrpGeo);
    SetParamInfof(PARAM_ROTATION, "Rotation", FF_TYPE_STANDARD);     SetParamGroup(PARAM_ROTATION, kGrpGeo);
    SetParamInfof(PARAM_FLIP_X, "Flip X", FF_TYPE_BOOLEAN);          SetParamGroup(PARAM_FLIP_X, kGrpGeo);
    SetParamInfof(PARAM_FLIP_Y, "Flip Y", FF_TYPE_BOOLEAN);          SetParamGroup(PARAM_FLIP_Y, kGrpGeo);

    const char* kGrpRun = "Beam Runners";
    SetParamInfof(PARAM_RUNNER_COUNT, "Beam Count", FF_TYPE_STANDARD); SetParamGroup(PARAM_RUNNER_COUNT, kGrpRun);
    {
        SetOptionParamInfo(PARAM_RUNNER_DIRECTION, "Runner Dir", 5, 0.0f);
        SetParamElementInfo(PARAM_RUNNER_DIRECTION, 0, "Free Run", 0.0f);
        SetParamElementInfo(PARAM_RUNNER_DIRECTION, 1, "Left / Right", 0.25f);
        SetParamElementInfo(PARAM_RUNNER_DIRECTION, 2, "Top / Bottom", 0.50f);
        SetParamElementInfo(PARAM_RUNNER_DIRECTION, 3, "Center Out", 0.75f);
        SetParamElementInfo(PARAM_RUNNER_DIRECTION, 4, "Center In", 1.0f);
        SetParamGroup(PARAM_RUNNER_DIRECTION, kGrpRun);
    }
    SetParamInfof(PARAM_RUNNER_SPEED, "Runner Speed", FF_TYPE_STANDARD); SetParamGroup(PARAM_RUNNER_SPEED, kGrpRun);
    SetParamInfof(PARAM_RUNNER_TAIL, "Runner Tail", FF_TYPE_STANDARD);   SetParamGroup(PARAM_RUNNER_TAIL, kGrpRun);
    SetParamInfof(PARAM_RUNNER_SPREAD, "Runner Spread", FF_TYPE_STANDARD); SetParamGroup(PARAM_RUNNER_SPREAD, kGrpRun);
    registerBeatSyncOption(PARAM_RUNNER_SYNC, "Runner Sync", kGrpRun);

    const char* kGrpSweep = "Sweep";
    {
        SetOptionParamInfo(PARAM_SWEEP_ACTION, "Sweep Action", 2, 0.0f);
        SetParamElementInfo(PARAM_SWEEP_ACTION, 0, "Erase", 0.0f);
        SetParamElementInfo(PARAM_SWEEP_ACTION, 1, "Reveal", 1.0f);
        SetParamGroup(PARAM_SWEEP_ACTION, kGrpSweep);
    }
    {
        SetOptionParamInfo(PARAM_SWEEP_STYLE, "Sweep Style", 2, 0.0f);
        SetParamElementInfo(PARAM_SWEEP_STYLE, 0, "Bar", 0.0f);
        SetParamElementInfo(PARAM_SWEEP_STYLE, 1, "Trace", 1.0f);
        SetParamGroup(PARAM_SWEEP_STYLE, kGrpSweep);
    }
    SetParamInfof(PARAM_SWEEP_TIME, "Sweep Time", FF_TYPE_STANDARD);      SetParamGroup(PARAM_SWEEP_TIME, kGrpSweep);
    SetParamInfof(PARAM_SWEEP_ANGLE, "Sweep Angle", FF_TYPE_STANDARD);    SetParamGroup(PARAM_SWEEP_ANGLE, kGrpSweep);
    SetParamInfof(PARAM_SWEEP_AUTO, "Auto Sweep", FF_TYPE_BOOLEAN);       SetParamGroup(PARAM_SWEEP_AUTO, kGrpSweep);
    SetParamInfof(PARAM_SWEEP_TRAIL_LEN, "Trail Len", FF_TYPE_STANDARD);  SetParamGroup(PARAM_SWEEP_TRAIL_LEN, kGrpSweep);
    SetParamInfof(PARAM_SWEEP_BAR_GLOW, "Bar Glow", FF_TYPE_STANDARD);    SetParamGroup(PARAM_SWEEP_BAR_GLOW, kGrpSweep);
    SetParamInfof(PARAM_SWEEP_SPARKS, "Laser Sparks", FF_TYPE_STANDARD);  SetParamGroup(PARAM_SWEEP_SPARKS, kGrpSweep);
    SetParamInfof(PARAM_FIRE_SWEEP, "Fire Sweep", FF_TYPE_EVENT);         SetParamGroup(PARAM_FIRE_SWEEP, kGrpSweep);
    registerBeatSyncOption(PARAM_SWEEP_SYNC, "Sweep Sync", kGrpSweep);

    const char* kGrpTrail = "Video Trail";
    {
        SetOptionParamInfo(PARAM_TRAIL_STYLE, "Trail Style", 4, 0.0f);
        SetParamElementInfo(PARAM_TRAIL_STYLE, 0, "None", 0.0f);
        SetParamElementInfo(PARAM_TRAIL_STYLE, 1, "Glow", 1.0f / 3.0f);
        SetParamElementInfo(PARAM_TRAIL_STYLE, 2, "Sparks", 2.0f / 3.0f);
        SetParamElementInfo(PARAM_TRAIL_STYLE, 3, "Glow + Sparks", 1.0f);
        SetParamGroup(PARAM_TRAIL_STYLE, kGrpTrail);
    }
    SetParamInfof(PARAM_TRAIL_AMOUNT, "Trail Amount", FF_TYPE_STANDARD);   SetParamGroup(PARAM_TRAIL_AMOUNT, kGrpTrail);
    SetParamInfof(PARAM_SPARK_DENSITY, "Spark Density", FF_TYPE_STANDARD); SetParamGroup(PARAM_SPARK_DENSITY, kGrpTrail);
    SetParamInfof(PARAM_SPARK_SIZE, "Spark Size", FF_TYPE_STANDARD);       SetParamGroup(PARAM_SPARK_SIZE, kGrpTrail);
    SetParamInfof(PARAM_SPARK_GRAVITY, "Spark Gravity", FF_TYPE_STANDARD); SetParamGroup(PARAM_SPARK_GRAVITY, kGrpTrail);
    SetParamInfof(PARAM_SPARK_FADE, "Spark Fade", FF_TYPE_STANDARD);       SetParamGroup(PARAM_SPARK_FADE, kGrpTrail);

    const char* kGrpBars = "Trace Bars";
    {
        SetOptionParamInfo(PARAM_BARS_DIRECTION, "Bars Dir", 5, 0.0f);
        SetParamElementInfo(PARAM_BARS_DIRECTION, 0, "Left", 0.0f);
        SetParamElementInfo(PARAM_BARS_DIRECTION, 1, "Right", 0.25f);
        SetParamElementInfo(PARAM_BARS_DIRECTION, 2, "Top", 0.50f);
        SetParamElementInfo(PARAM_BARS_DIRECTION, 3, "Bottom", 0.75f);
        SetParamElementInfo(PARAM_BARS_DIRECTION, 4, "Grid (Both)", 1.0f);
        SetParamGroup(PARAM_BARS_DIRECTION, kGrpBars);
    }
    SetParamInfof(PARAM_BAR_WIDTH, "Bar Width", FF_TYPE_STANDARD);   SetParamGroup(PARAM_BAR_WIDTH, kGrpBars);
    SetParamInfof(PARAM_BAR_GAP, "Bar Gap", FF_TYPE_STANDARD);       SetParamGroup(PARAM_BAR_GAP, kGrpBars);
    SetParamInfof(PARAM_BAR_SPEED, "Bar Speed", FF_TYPE_STANDARD);   SetParamGroup(PARAM_BAR_SPEED, kGrpBars);
    registerBeatSyncOption(PARAM_BARS_SYNC, "Bars Sync", kGrpBars);

    const char* kGrpSpot = "Spotlight";
    SetParamInfof(PARAM_SPOT_SIZE, "Spot Size", FF_TYPE_STANDARD);         SetParamGroup(PARAM_SPOT_SIZE, kGrpSpot);
    SetParamInfof(PARAM_SPOT_RANGE, "Spot Range", FF_TYPE_STANDARD);       SetParamGroup(PARAM_SPOT_RANGE, kGrpSpot);
    SetParamInfof(PARAM_SPOT_SPEED, "Spot Speed", FF_TYPE_STANDARD);       SetParamGroup(PARAM_SPOT_SPEED, kGrpSpot);
    SetParamInfof(PARAM_SPOT_CHAOS, "Spot Chaos", FF_TYPE_STANDARD);       SetParamGroup(PARAM_SPOT_CHAOS, kGrpSpot);
    SetParamInfof(PARAM_SPOT_AFTERGLOW, "Afterglow", FF_TYPE_STANDARD);    SetParamGroup(PARAM_SPOT_AFTERGLOW, kGrpSpot);
    SetParamInfof(PARAM_SPOT_RIM_GLOW, "Rim Glow", FF_TYPE_STANDARD);      SetParamGroup(PARAM_SPOT_RIM_GLOW, kGrpSpot);
    SetParamInfof(PARAM_SPOT_WHITE, "Spot White", FF_TYPE_BOOLEAN);        SetParamGroup(PARAM_SPOT_WHITE, kGrpSpot);
    SetParamInfof(PARAM_SPOT_HUE, "Spot Hue", FF_TYPE_HUE);                SetParamGroup(PARAM_SPOT_HUE, kGrpSpot);
    registerBeatSyncOption(PARAM_SPOT_SYNC, "Spot Sync", kGrpSpot);

    const char* kGrpCannon = "Laser Cannon";
    SetParamInfof(PARAM_CANNON_RATE, "Fire Rate", FF_TYPE_STANDARD);        SetParamGroup(PARAM_CANNON_RATE, kGrpCannon);
    SetParamInfof(PARAM_CANNON_CHAOS, "Fire Chaos", FF_TYPE_STANDARD);      SetParamGroup(PARAM_CANNON_CHAOS, kGrpCannon);
    SetParamInfof(PARAM_CANNON_HIT_COUNT, "Hit Count", FF_TYPE_STANDARD);   SetParamGroup(PARAM_CANNON_HIT_COUNT, kGrpCannon);
    SetParamInfof(PARAM_CANNON_RIPPLE, "Ripple", FF_TYPE_STANDARD);         SetParamGroup(PARAM_CANNON_RIPPLE, kGrpCannon);
    SetParamInfof(PARAM_CANNON_RIPPLE_HUE, "Ripple Hue", FF_TYPE_HUE);      SetParamGroup(PARAM_CANNON_RIPPLE_HUE, kGrpCannon);
    registerBeatSyncOption(PARAM_CANNON_SYNC, "Cannon Sync", kGrpCannon);

    const char* kGrpRev = "Trace Reveal";
    {
        SetOptionParamInfo(PARAM_REVEAL_ORDER, "Draw Order", 4, 0.0f);
        SetParamElementInfo(PARAM_REVEAL_ORDER, 0, "Left to Right", 0.0f);
        SetParamElementInfo(PARAM_REVEAL_ORDER, 1, "Right to Left", 1.0f / 3.0f);
        SetParamElementInfo(PARAM_REVEAL_ORDER, 2, "Top to Bottom", 2.0f / 3.0f);
        SetParamElementInfo(PARAM_REVEAL_ORDER, 3, "Bottom to Top", 1.0f);
        SetParamGroup(PARAM_REVEAL_ORDER, kGrpRev);
    }
    SetParamInfof(PARAM_REVEAL_SPEED, "Trace Speed", FF_TYPE_STANDARD); SetParamGroup(PARAM_REVEAL_SPEED, kGrpRev);
    SetParamInfof(PARAM_REVEAL_TAIL, "Reveal Tail", FF_TYPE_STANDARD);  SetParamGroup(PARAM_REVEAL_TAIL, kGrpRev);
    registerBeatSyncOption(PARAM_REVEAL_SYNC, "Reveal Sync", kGrpRev);
}

// ============================================================================
// Parameter Conversion & Color Utilities
// ============================================================================
int FFGLLaserBridge::paramToModeIndex(float val) {
    return std::clamp(static_cast<int>(val * 7.99f), 0, 7);
}

int FFGLLaserBridge::paramToOptionIndex(float val, int count) {
    if (count <= 1) return 0;
    const float scale = static_cast<float>(count) - 0.01f;
    return std::clamp(static_cast<int>(val * scale), 0, count - 1);
}

void FFGLLaserBridge::hsvHueToRgb(float hue01, uint8_t out_rgb[3]) {
    float h = std::fmod(hue01, 1.0f);
    if (h < 0.0f) h += 1.0f;
    float h6 = h * 6.0f;
    int sector = static_cast<int>(h6) % 6;
    float f = h6 - std::floor(h6);
    float r = 0.0f, g = 0.0f, b = 0.0f;
    switch (sector) {
        case 0: r = 1.0f; g = f;       b = 0.0f;    break;
        case 1: r = 1.0f - f; g = 1.0f; b = 0.0f;   break;
        case 2: r = 0.0f; g = 1.0f;    b = f;       break;
        case 3: r = 0.0f; g = 1.0f - f; b = 1.0f;   break;
        case 4: r = f;    g = 0.0f;    b = 1.0f;    break;
        default: r = 1.0f; g = 0.0f;   b = 1.0f - f; break;
    }
    out_rgb[0] = static_cast<uint8_t>(std::clamp(r * 255.0f, 0.0f, 255.0f));
    out_rgb[1] = static_cast<uint8_t>(std::clamp(g * 255.0f, 0.0f, 255.0f));
    out_rgb[2] = static_cast<uint8_t>(std::clamp(b * 255.0f, 0.0f, 255.0f));
}

float FFGLLaserBridge::rgbToHue01(const uint8_t rgb[3]) {
    float r = rgb[0] / 255.0f;
    float g = rgb[1] / 255.0f;
    float b = rgb[2] / 255.0f;
    float cmax = std::max({r, g, b});
    float cmin = std::min({r, g, b});
    float d = cmax - cmin;
    if (d < 1e-5f) return 0.0f;
    float h = 0.0f;
    if (cmax == r)      h = std::fmod((g - b) / d, 6.0f);
    else if (cmax == g) h = ((b - r) / d) + 2.0f;
    else                h = ((r - g) / d) + 4.0f;
    h /= 6.0f;
    if (h < 0.0f) h += 1.0f;
    return std::clamp(h, 0.0f, 1.0f);
}

const char* FFGLLaserBridge::beatDivisionDisplayName(BeatDivision div) {
    switch (div) {
        case BeatDivision::Div4Bars: return "sync 4 bars";
        case BeatDivision::Div2Bars: return "sync 2 bars";
        case BeatDivision::Div1Bar:  return "sync 1 bar";
        case BeatDivision::Div1_2:   return "sync 1/2";
        case BeatDivision::Div1_4:   return "sync 1/4";
        case BeatDivision::Div1_8:   return "sync 1/8";
        case BeatDivision::Div1_16:  return "sync 1/16";
        default:                     return "free";
    }
}

// ============================================================================
// FFGL Parameter Get / Set / Display / BeatInfo
// ============================================================================
FFResult FFGLLaserBridge::SetFloatParameter(unsigned int dwIndex, float value) {
    if (dwIndex >= PARAM_COUNT) {
        return FF_FAIL;
    }

    const float clamped = std::clamp(value, 0.0f, 1.0f);
    m_params[dwIndex].store(clamped, std::memory_order_relaxed);

    // Rising-edge trigger for Fire Sweep event button
    if (dwIndex == PARAM_FIRE_SWEEP) {
        const float prev = m_prevFireSweepParam.exchange(clamped, std::memory_order_relaxed);
        if (clamped > 0.5f && prev <= 0.5f) {
            m_engine.triggerSweep();
        }
    }

    updateConfigFromParams();
    return FF_SUCCESS;
}

float FFGLLaserBridge::GetFloatParameter(unsigned int index) {
    if (index < PARAM_COUNT) {
        return m_params[index].load(std::memory_order_relaxed);
    }
    return 0.0f;
}

void FFGLLaserBridge::SetBeatInfo(float host_bpm, float host_bar_phase) {
    CFFGLPlugin::SetBeatInfo(host_bpm, host_bar_phase);
    if (host_bpm >= 10.0f && host_bpm <= 400.0f) {
        m_hostBpm.store(host_bpm, std::memory_order_relaxed);
        m_hostBarPhase.store(host_bar_phase, std::memory_order_relaxed);
        m_hasHostBeatInfo.store(true, std::memory_order_release);
        // Feed Resolume's native FFGL tempo/phase into both sync client and engine
        m_syncClient.setExternalBeatInfo(host_bpm, host_bar_phase);
        m_engine.updateTempoAndClip(host_bpm, host_bar_phase, false);
    }
}

char* FFGLLaserBridge::GetParameterDisplay(unsigned int index) {
    if (index >= PARAM_COUNT) return nullptr;

    const float v = m_params[index].load(std::memory_order_relaxed);

    switch (index) {
        // Output & Scanner
        case PARAM_MODE: {
            static const char* names[8] = {
                "Trace Clip", "Grid", "Beam Runners", "Sweep",
                "Trace Bars", "Spotlight", "Laser Cannon", "Trace Reveal"
            };
            std::snprintf(m_displayString, sizeof(m_displayString), "%s", names[paramToModeIndex(v)]);
            break;
        }
        case PARAM_ZONE: {
            int z = std::clamp(static_cast<int>(v * 31.99f) + 1, 1, 32);
            std::snprintf(m_displayString, sizeof(m_displayString), "Zone %d", z);
            break;
        }
        case PARAM_ARM_LASER:
            std::snprintf(m_displayString, sizeof(m_displayString), "%s", (v > 0.5f) ? "ARMED" : "OFF");
            break;
        case PARAM_BLACKOUT:
            std::snprintf(m_displayString, sizeof(m_displayString), "%s", (v > 0.5f) ? "BLACKOUT" : "OFF");
            break;
        case PARAM_STATIC_GUARD:
            std::snprintf(m_displayString, sizeof(m_displayString), "%s", (v > 0.5f) ? "ON" : "OFF");
            break;
        case PARAM_INTENSITY:
            std::snprintf(m_displayString, sizeof(m_displayString), "%d%%", static_cast<int>(std::lround(v * 100.0f)));
            break;
        case PARAM_COLOR_MODE: {
            static const char* names[3] = {"Clip", "Fixed White", "Fixed Color"};
            std::snprintf(m_displayString, sizeof(m_displayString), "%s", names[paramToOptionIndex(v, 3)]);
            break;
        }
        case PARAM_FIXED_COLOR_HUE:
        case PARAM_KEY_HUE:
        case PARAM_SPOT_HUE:
        case PARAM_CANNON_RIPPLE_HUE:
            std::snprintf(m_displayString, sizeof(m_displayString), "%d deg", static_cast<int>(std::lround(v * 360.0f)));
            break;
        case PARAM_SCAN_RATE: {
            int k = static_cast<int>(std::lround(8.0f + v * 32.0f));
            std::snprintf(m_displayString, sizeof(m_displayString), "%d kpps", k);
            break;
        }
        case PARAM_POINT_SPACING: {
            float sp = 0.005f + v * 0.095f;
            std::snprintf(m_displayString, sizeof(m_displayString), "%.3f", sp);
            break;
        }
        case PARAM_CORNER_ANGLE: {
            int deg = static_cast<int>(std::lround(10.0f + v * 80.0f));
            std::snprintf(m_displayString, sizeof(m_displayString), "%d deg", deg);
            break;
        }
        case PARAM_CORNER_DWELL:
        case PARAM_BLANK_DWELL: {
            int pts = static_cast<int>(std::lround(v * 16.0f));
            std::snprintf(m_displayString, sizeof(m_displayString), "%d pts", pts);
            break;
        }
        case PARAM_MAX_POINTS: {
            int pts = static_cast<int>(std::lround(100.0f + v * 3900.0f));
            std::snprintf(m_displayString, sizeof(m_displayString), "%d pts", pts);
            break;
        }
        case PARAM_VIDEO_DELAY: {
            int ms = static_cast<int>(std::lround(v * 100.0f));
            if (ms == 0) std::snprintf(m_displayString, sizeof(m_displayString), "0 ms");
            else         std::snprintf(m_displayString, sizeof(m_displayString), "laser +%d ms", ms);
            break;
        }

        // Image & Mask
        case PARAM_BRIGHTNESS: {
            int pct = static_cast<int>(std::lround((v * 2.0f - 1.0f) * 100.0f));
            std::snprintf(m_displayString, sizeof(m_displayString), "%+d%%", pct);
            break;
        }
        case PARAM_CONTRAST: {
            float c = v * 3.0f;
            std::snprintf(m_displayString, sizeof(m_displayString), "%.2fx", c);
            break;
        }
        case PARAM_INVERT_MASK:
        case PARAM_COLOR_KEY:
        case PARAM_KEY_WHITE:
        case PARAM_SHOW_MASK:
        case PARAM_FLIP_X:
        case PARAM_FLIP_Y:
        case PARAM_SWEEP_AUTO:
        case PARAM_SPOT_WHITE:
            std::snprintf(m_displayString, sizeof(m_displayString), "%s", (v > 0.5f) ? "ON" : "OFF");
            break;
        case PARAM_EXTRACT_FROM: {
            static const char* names[3] = {"Luma", "Alpha", "Edges"};
            std::snprintf(m_displayString, sizeof(m_displayString), "%s", names[paramToOptionIndex(v, 3)]);
            break;
        }
        case PARAM_THRESHOLD:
        case PARAM_MIN_SHAPE_SIZE:
        case PARAM_SMOOTHING:
        case PARAM_RUNNER_TAIL:
        case PARAM_RUNNER_SPREAD:
        case PARAM_SWEEP_TRAIL_LEN:
        case PARAM_SWEEP_BAR_GLOW:
        case PARAM_TRAIL_AMOUNT:
        case PARAM_SPARK_DENSITY:
        case PARAM_SPARK_SIZE:
        case PARAM_BAR_WIDTH:
        case PARAM_BAR_GAP:
        case PARAM_SPOT_SIZE:
        case PARAM_SPOT_RANGE:
        case PARAM_SPOT_CHAOS:
        case PARAM_SPOT_RIM_GLOW:
        case PARAM_CANNON_CHAOS:
        case PARAM_CANNON_RIPPLE:
        case PARAM_REVEAL_TAIL:
            std::snprintf(m_displayString, sizeof(m_displayString), "%d%%", static_cast<int>(std::lround(v * 100.0f)));
            break;
        case PARAM_KEY_TOLERANCE: {
            int deg = static_cast<int>(std::lround(5.0f + v * 175.0f));
            std::snprintf(m_displayString, sizeof(m_displayString), "+/-%d deg", deg);
            break;
        }
        case PARAM_MAX_SHAPES: {
            int s = std::clamp(static_cast<int>(std::lround(1.0f + v * 63.0f)), 1, 64);
            std::snprintf(m_displayString, sizeof(m_displayString), "%d shapes", s);
            break;
        }

        // Geometry
        case PARAM_POS_X:
        case PARAM_POS_Y: {
            int pct = static_cast<int>(std::lround((v * 2.0f - 1.0f) * 100.0f));
            std::snprintf(m_displayString, sizeof(m_displayString), "%+d%%", pct);
            break;
        }
        case PARAM_SCALE_X:
        case PARAM_SCALE_Y: {
            int pct = static_cast<int>(std::lround((0.1f + v * 1.9f) * 100.0f));
            std::snprintf(m_displayString, sizeof(m_displayString), "%d%%", pct);
            break;
        }
        case PARAM_ROTATION: {
            int deg = static_cast<int>(std::lround((v * 2.0f - 1.0f) * 180.0f));
            std::snprintf(m_displayString, sizeof(m_displayString), "%+d deg", deg);
            break;
        }

        // Beam Runners
        case PARAM_RUNNER_COUNT: {
            int beams = std::clamp(static_cast<int>(std::lround(1.0f + v * 31.0f)), 1, 32);
            int maxPts = static_cast<int>(std::lround(100.0f + m_params[PARAM_MAX_POINTS].load(std::memory_order_relaxed) * 3900.0f));
            int perBeam = std::max(1, maxPts / beams);
            std::snprintf(m_displayString, sizeof(m_displayString), "%d beams (%d pts/beam)", beams, perBeam);
            break;
        }
        case PARAM_RUNNER_DIRECTION: {
            static const char* names[5] = {"Free Run", "Left / Right", "Top / Bottom", "Center Out", "Center In"};
            std::snprintf(m_displayString, sizeof(m_displayString), "%s", names[paramToOptionIndex(v, 5)]);
            break;
        }
        case PARAM_RUNNER_SPEED:
        case PARAM_BAR_SPEED:
        case PARAM_SPOT_SPEED:
        case PARAM_REVEAL_SPEED: {
            float spd = 0.1f + v * 4.9f;
            std::snprintf(m_displayString, sizeof(m_displayString), "%.2fx", spd);
            break;
        }

        // Sweep & Video Trail
        case PARAM_SWEEP_ACTION:
            std::snprintf(m_displayString, sizeof(m_displayString), "%s", (v > 0.5f) ? "Reveal" : "Erase");
            break;
        case PARAM_SWEEP_STYLE:
            std::snprintf(m_displayString, sizeof(m_displayString), "%s", (v > 0.5f) ? "Trace" : "Bar");
            break;
        case PARAM_SWEEP_TIME: {
            float sec = 0.3f + v * 11.7f;
            std::snprintf(m_displayString, sizeof(m_displayString), "%.2f s", sec);
            break;
        }
        case PARAM_SWEEP_ANGLE: {
            int deg = static_cast<int>(std::lround(v * 360.0f));
            std::snprintf(m_displayString, sizeof(m_displayString), "%d deg", deg);
            break;
        }
        case PARAM_SWEEP_SPARKS: {
            int sp = static_cast<int>(std::lround(v * 64.0f));
            std::snprintf(m_displayString, sizeof(m_displayString), "%d sparks", sp);
            break;
        }
        case PARAM_FIRE_SWEEP:
            std::snprintf(m_displayString, sizeof(m_displayString), "%s", (v > 0.5f) ? "FIRE!" : "Ready");
            break;
        case PARAM_TRAIL_STYLE: {
            static const char* names[4] = {"None", "Glow", "Sparks", "Glow + Sparks"};
            std::snprintf(m_displayString, sizeof(m_displayString), "%s", names[paramToOptionIndex(v, 4)]);
            break;
        }
        case PARAM_SPARK_GRAVITY:
        case PARAM_SPARK_FADE:
            std::snprintf(m_displayString, sizeof(m_displayString), "%.2f", v * 2.0f);
            break;

        // Trace Bars
        case PARAM_BARS_DIRECTION: {
            static const char* names[5] = {"Left", "Right", "Top", "Bottom", "Grid (Both)"};
            std::snprintf(m_displayString, sizeof(m_displayString), "%s", names[paramToOptionIndex(v, 5)]);
            break;
        }

        // Spotlight
        case PARAM_SPOT_AFTERGLOW: {
            float sec = v * 3.0f;
            std::snprintf(m_displayString, sizeof(m_displayString), "%.2f s", sec);
            break;
        }

        // Laser Cannon
        case PARAM_CANNON_RATE: {
            float r = 0.5f + v * 15.5f;
            std::snprintf(m_displayString, sizeof(m_displayString), "%.1f /s", r);
            break;
        }
        case PARAM_CANNON_HIT_COUNT: {
            int hits = std::clamp(static_cast<int>(std::lround(1.0f + v * 63.0f)), 1, 64);
            std::snprintf(m_displayString, sizeof(m_displayString), "%d hits", hits);
            break;
        }

        // Trace Reveal
        case PARAM_REVEAL_ORDER: {
            static const char* names[4] = {"Left to Right", "Right to Left", "Top to Bottom", "Bottom to Top"};
            std::snprintf(m_displayString, sizeof(m_displayString), "%s", names[paramToOptionIndex(v, 4)]);
            break;
        }

        // Musical Beat Sync Options
        case PARAM_RUNNER_SYNC:
        case PARAM_SWEEP_SYNC:
        case PARAM_BARS_SYNC:
        case PARAM_SPOT_SYNC:
        case PARAM_CANNON_SYNC:
        case PARAM_REVEAL_SYNC: {
            auto div = static_cast<BeatDivision>(paramToOptionIndex(v, 8));
            std::snprintf(m_displayString, sizeof(m_displayString), "%s", beatDivisionDisplayName(div));
            break;
        }

        default:
            std::snprintf(m_displayString, sizeof(m_displayString), "%.2f", v);
            break;
    }

    return m_displayString;
}

// ============================================================================
// Thread-Safe Parameter -> LaserBridgeConfig Wiring (100% Wired, Zero Dead Sliders)
// ============================================================================
void FFGLLaserBridge::updateConfigFromParams() {
    auto p = [this](unsigned int idx) {
        return m_params[idx].load(std::memory_order_relaxed);
    };

    m_configSnapshot.modify([&](LaserBridgeConfig& cfg) {
        // Output & Scanner
        cfg.mode = static_cast<OperationalMode>(paramToModeIndex(p(PARAM_MODE)));

        const uint16_t zone_idx = static_cast<uint16_t>(std::clamp(static_cast<int>(p(PARAM_ZONE) * 31.99f) + 1, 1, 32));
        if (cfg.target_zone_count <= 1) {
            cfg.setSingleZone(zone_idx);
        } else {
            cfg.zone = zone_idx;
            cfg.target_zones[0] = static_cast<uint8_t>(zone_idx);
        }

        cfg.arm_laser = (p(PARAM_ARM_LASER) > 0.5f);
        cfg.blackout = (p(PARAM_BLACKOUT) > 0.5f);
        cfg.static_guard = (p(PARAM_STATIC_GUARD) > 0.5f);
        cfg.intensity = p(PARAM_INTENSITY);

        // Color Mode: 0=Clip, 1=Fixed White, 2=Fixed Color
        const int colorOpt = paramToOptionIndex(p(PARAM_COLOR_MODE), 3);
        if (colorOpt == 0)      cfg.color_mode = ColorMode::ClipColor;
        else if (colorOpt == 1) cfg.color_mode = ColorMode::FixedWhite;
        else                    cfg.color_mode = ColorMode::FixedColor;
        hsvHueToRgb(p(PARAM_FIXED_COLOR_HUE), cfg.fixed_color);

        cfg.scan_rate_kpps = static_cast<uint16_t>(std::lround(8.0f + p(PARAM_SCAN_RATE) * 32.0f));
        cfg.point_spacing = 0.005f + p(PARAM_POINT_SPACING) * 0.095f;
        cfg.corner_angle_deg = 10.0f + p(PARAM_CORNER_ANGLE) * 80.0f;
        cfg.corner_dwell = static_cast<uint16_t>(std::lround(p(PARAM_CORNER_DWELL) * 16.0f));
        cfg.blank_dwell = static_cast<uint16_t>(std::lround(p(PARAM_BLANK_DWELL) * 16.0f));
        cfg.maximum_points = static_cast<uint32_t>(std::lround(100.0f + p(PARAM_MAX_POINTS) * 3900.0f));
        cfg.video_delay_ms = p(PARAM_VIDEO_DELAY) * 100.0f;

        // Image Conditioning & Mask
        cfg.brightness = p(PARAM_BRIGHTNESS) * 2.0f - 1.0f;
        cfg.contrast = p(PARAM_CONTRAST) * 3.0f;
        cfg.invert_mask = (p(PARAM_INVERT_MASK) > 0.5f);
        cfg.extract_from = static_cast<ExtractionMode>(paramToOptionIndex(p(PARAM_EXTRACT_FROM), 3));
        cfg.threshold = p(PARAM_THRESHOLD);
        cfg.color_key = (p(PARAM_COLOR_KEY) > 0.5f);
        hsvHueToRgb(p(PARAM_KEY_HUE), cfg.key_color);
        cfg.key_tolerance_deg = 5.0f + p(PARAM_KEY_TOLERANCE) * 175.0f;
        cfg.key_white = (p(PARAM_KEY_WHITE) > 0.5f);
        cfg.min_shape_size = 0.001f + p(PARAM_MIN_SHAPE_SIZE) * 0.199f;
        cfg.smoothing = 0.0005f + p(PARAM_SMOOTHING) * 0.0495f;
        cfg.max_shapes = static_cast<uint16_t>(std::clamp(static_cast<int>(std::lround(1.0f + p(PARAM_MAX_SHAPES) * 63.0f)), 1, 64));
        cfg.show_mask = (p(PARAM_SHOW_MASK) > 0.5f);

        // Geometry Transform (preserves Desktop-synced corner_pin, regions, zone_calibrations!)
        cfg.geometry.pos_x = p(PARAM_POS_X) * 2.0f - 1.0f;
        cfg.geometry.pos_y = p(PARAM_POS_Y) * 2.0f - 1.0f;
        cfg.geometry.scale_x = 0.1f + p(PARAM_SCALE_X) * 1.9f;
        cfg.geometry.scale_y = 0.1f + p(PARAM_SCALE_Y) * 1.9f;
        cfg.geometry.uniform_scale = false; // Allow independent Scale X / Scale Y
        cfg.geometry.rotation_deg = (p(PARAM_ROTATION) * 2.0f - 1.0f) * 180.0f;
        cfg.geometry.flip_x = (p(PARAM_FLIP_X) > 0.5f);
        cfg.geometry.flip_y = (p(PARAM_FLIP_Y) > 0.5f);

        // Beam Runners
        cfg.runner_count = static_cast<uint16_t>(std::clamp(static_cast<int>(std::lround(1.0f + p(PARAM_RUNNER_COUNT) * 31.0f)), 1, 32));
        cfg.runner_direction = static_cast<uint8_t>(paramToOptionIndex(p(PARAM_RUNNER_DIRECTION), 5));
        cfg.runner_speed = 0.1f + p(PARAM_RUNNER_SPEED) * 4.9f;
        cfg.runner_tail = p(PARAM_RUNNER_TAIL);
        cfg.runner_spread = p(PARAM_RUNNER_SPREAD);
        cfg.runner_sync = static_cast<BeatDivision>(paramToOptionIndex(p(PARAM_RUNNER_SYNC), 8));

        // Sweep
        cfg.sweep_action = static_cast<SweepAction>(paramToOptionIndex(p(PARAM_SWEEP_ACTION), 2));
        cfg.sweep_style = static_cast<SweepStyle>(paramToOptionIndex(p(PARAM_SWEEP_STYLE), 2));
        cfg.sweep_time_sec = 0.3f + p(PARAM_SWEEP_TIME) * 11.7f;
        cfg.sweep_angle_deg = p(PARAM_SWEEP_ANGLE) * 360.0f;
        cfg.auto_sweep = (p(PARAM_SWEEP_AUTO) > 0.5f);
        cfg.sweep_trail_length = p(PARAM_SWEEP_TRAIL_LEN);
        cfg.sweep_bar_glow = p(PARAM_SWEEP_BAR_GLOW);
        cfg.sweep_laser_sparks = static_cast<uint16_t>(std::lround(p(PARAM_SWEEP_SPARKS) * 64.0f));
        cfg.fire_sweep_trigger = (p(PARAM_FIRE_SWEEP) > 0.5f);
        cfg.sweep_sync = static_cast<BeatDivision>(paramToOptionIndex(p(PARAM_SWEEP_SYNC), 8));

        // Video Trail
        cfg.trail_style = static_cast<VideoTrailStyle>(paramToOptionIndex(p(PARAM_TRAIL_STYLE), 4));
        cfg.trail_amount = p(PARAM_TRAIL_AMOUNT);
        cfg.spark_density = p(PARAM_SPARK_DENSITY);
        cfg.spark_size = 0.005f + p(PARAM_SPARK_SIZE) * 0.075f;
        cfg.spark_gravity = p(PARAM_SPARK_GRAVITY) * 2.0f;
        cfg.spark_fade = p(PARAM_SPARK_FADE) * 2.0f;

        // Trace Bars
        cfg.bars_direction = static_cast<BarsDirection>(paramToOptionIndex(p(PARAM_BARS_DIRECTION), 5));
        cfg.bar_width = 0.02f + p(PARAM_BAR_WIDTH) * 0.48f;
        cfg.bar_gap = 0.02f + p(PARAM_BAR_GAP) * 0.48f;
        cfg.bar_speed = 0.1f + p(PARAM_BAR_SPEED) * 4.9f;
        cfg.bars_sync = static_cast<BeatDivision>(paramToOptionIndex(p(PARAM_BARS_SYNC), 8));

        // Spotlight
        cfg.spot_size = 0.05f + p(PARAM_SPOT_SIZE) * 0.70f;
        cfg.spot_move_range = p(PARAM_SPOT_RANGE);
        cfg.spot_move_speed = 0.1f + p(PARAM_SPOT_SPEED) * 4.9f;
        cfg.spot_randomness = p(PARAM_SPOT_CHAOS);
        cfg.spot_afterglow = p(PARAM_SPOT_AFTERGLOW) * 3.0f;
        cfg.spot_rim_glow = p(PARAM_SPOT_RIM_GLOW);
        cfg.spot_white = (p(PARAM_SPOT_WHITE) > 0.5f);
        hsvHueToRgb(p(PARAM_SPOT_HUE), cfg.spot_color);
        cfg.spot_sync = static_cast<BeatDivision>(paramToOptionIndex(p(PARAM_SPOT_SYNC), 8));

        // Laser Cannon
        cfg.cannon_shots_per_sec = 0.5f + p(PARAM_CANNON_RATE) * 15.5f;
        cfg.cannon_fire_chaos = p(PARAM_CANNON_CHAOS);
        cfg.cannon_hit_count = static_cast<uint16_t>(std::clamp(static_cast<int>(std::lround(1.0f + p(PARAM_CANNON_HIT_COUNT) * 63.0f)), 1, 64));
        cfg.cannon_ripple_intensity = p(PARAM_CANNON_RIPPLE);
        hsvHueToRgb(p(PARAM_CANNON_RIPPLE_HUE), cfg.cannon_ripple_tint);
        std::memcpy(cfg.cannon_ripple_color, cfg.cannon_ripple_tint, 3);
        cfg.cannon_sync = static_cast<BeatDivision>(paramToOptionIndex(p(PARAM_CANNON_SYNC), 8));

        // Trace Reveal
        cfg.reveal_draw_order = static_cast<DrawOrder>(paramToOptionIndex(p(PARAM_REVEAL_ORDER), 4));
        cfg.reveal_pen_speed = 0.1f + p(PARAM_REVEAL_SPEED) * 4.9f;
        cfg.reveal_tail_length = p(PARAM_REVEAL_TAIL);
        cfg.reveal_sync = static_cast<BeatDivision>(paramToOptionIndex(p(PARAM_REVEAL_SYNC), 8));

        cfg.clampAndSanitize();
    });
}

void FFGLLaserBridge::syncParamsFromConfig(const LaserBridgeConfig& cfg) {
    auto setAndNotify = [this](unsigned int idx, float val) {
        const float clamped = std::clamp(val, 0.0f, 1.0f);
        const float prev = m_params[idx].exchange(clamped, std::memory_order_relaxed);
        if (std::fabs(prev - clamped) > 1e-4f) {
            RaiseParamEvent(idx, FF_EVENT_FLAG_VALUE);
        }
    };

    setAndNotify(PARAM_MODE, static_cast<float>(std::clamp(static_cast<int>(cfg.mode), 0, 7)) / 7.0f);
    setAndNotify(PARAM_ZONE, static_cast<float>(std::clamp<int>(cfg.zone, 1, 32) - 1) / 31.0f);
    setAndNotify(PARAM_ARM_LASER, cfg.arm_laser ? 1.0f : 0.0f);
    setAndNotify(PARAM_BLACKOUT, cfg.blackout ? 1.0f : 0.0f);
    setAndNotify(PARAM_STATIC_GUARD, cfg.static_guard ? 1.0f : 0.0f);
    setAndNotify(PARAM_INTENSITY, cfg.intensity);

    float cmVal = 0.0f;
    if (cfg.color_mode == ColorMode::FixedWhite) cmVal = 0.5f;
    else if (cfg.color_mode == ColorMode::FixedColor) cmVal = 1.0f;
    setAndNotify(PARAM_COLOR_MODE, cmVal);
    setAndNotify(PARAM_FIXED_COLOR_HUE, rgbToHue01(cfg.fixed_color));

    setAndNotify(PARAM_SCAN_RATE, (static_cast<float>(cfg.scan_rate_kpps) - 8.0f) / 32.0f);
    setAndNotify(PARAM_POINT_SPACING, (cfg.point_spacing - 0.005f) / 0.095f);
    setAndNotify(PARAM_CORNER_ANGLE, (cfg.corner_angle_deg - 10.0f) / 80.0f);
    setAndNotify(PARAM_CORNER_DWELL, static_cast<float>(cfg.corner_dwell) / 16.0f);
    setAndNotify(PARAM_BLANK_DWELL, static_cast<float>(cfg.blank_dwell) / 16.0f);
    setAndNotify(PARAM_MAX_POINTS, (static_cast<float>(cfg.maximum_points) - 100.0f) / 3900.0f);
    setAndNotify(PARAM_VIDEO_DELAY, cfg.video_delay_ms / 100.0f);

    setAndNotify(PARAM_BRIGHTNESS, (cfg.brightness + 1.0f) * 0.5f);
    setAndNotify(PARAM_CONTRAST, cfg.contrast / 3.0f);
    setAndNotify(PARAM_INVERT_MASK, cfg.invert_mask ? 1.0f : 0.0f);
    setAndNotify(PARAM_EXTRACT_FROM, static_cast<float>(static_cast<int>(cfg.extract_from)) / 2.0f);
    setAndNotify(PARAM_THRESHOLD, cfg.threshold);
    setAndNotify(PARAM_COLOR_KEY, cfg.color_key ? 1.0f : 0.0f);
    setAndNotify(PARAM_KEY_HUE, rgbToHue01(cfg.key_color));
    setAndNotify(PARAM_KEY_TOLERANCE, (cfg.key_tolerance_deg - 5.0f) / 175.0f);
    setAndNotify(PARAM_KEY_WHITE, cfg.key_white ? 1.0f : 0.0f);
    setAndNotify(PARAM_MIN_SHAPE_SIZE, (cfg.min_shape_size - 0.001f) / 0.199f);
    setAndNotify(PARAM_SMOOTHING, (cfg.smoothing - 0.0005f) / 0.0495f);
    setAndNotify(PARAM_MAX_SHAPES, (static_cast<float>(cfg.max_shapes) - 1.0f) / 63.0f);
    setAndNotify(PARAM_SHOW_MASK, cfg.show_mask ? 1.0f : 0.0f);

    setAndNotify(PARAM_POS_X, (cfg.geometry.pos_x + 1.0f) * 0.5f);
    setAndNotify(PARAM_POS_Y, (cfg.geometry.pos_y + 1.0f) * 0.5f);
    setAndNotify(PARAM_SCALE_X, (cfg.geometry.scale_x - 0.1f) / 1.9f);
    setAndNotify(PARAM_SCALE_Y, (cfg.geometry.scale_y - 0.1f) / 1.9f);
    setAndNotify(PARAM_ROTATION, (cfg.geometry.rotation_deg / 180.0f + 1.0f) * 0.5f);
    setAndNotify(PARAM_FLIP_X, cfg.geometry.flip_x ? 1.0f : 0.0f);
    setAndNotify(PARAM_FLIP_Y, cfg.geometry.flip_y ? 1.0f : 0.0f);

    setAndNotify(PARAM_RUNNER_COUNT, (static_cast<float>(cfg.runner_count) - 1.0f) / 31.0f);
    setAndNotify(PARAM_RUNNER_DIRECTION, static_cast<float>(cfg.runner_direction) / 4.0f);
    setAndNotify(PARAM_RUNNER_SPEED, (cfg.runner_speed - 0.1f) / 4.9f);
    setAndNotify(PARAM_RUNNER_TAIL, cfg.runner_tail);
    setAndNotify(PARAM_RUNNER_SPREAD, cfg.runner_spread);
    setAndNotify(PARAM_RUNNER_SYNC, static_cast<float>(static_cast<int>(cfg.runner_sync)) / 7.0f);

    setAndNotify(PARAM_SWEEP_ACTION, static_cast<float>(static_cast<int>(cfg.sweep_action)));
    setAndNotify(PARAM_SWEEP_STYLE, static_cast<float>(static_cast<int>(cfg.sweep_style)));
    setAndNotify(PARAM_SWEEP_TIME, (cfg.sweep_time_sec - 0.3f) / 11.7f);
    setAndNotify(PARAM_SWEEP_ANGLE, cfg.sweep_angle_deg / 360.0f);
    setAndNotify(PARAM_SWEEP_AUTO, cfg.auto_sweep ? 1.0f : 0.0f);
    setAndNotify(PARAM_SWEEP_TRAIL_LEN, cfg.sweep_trail_length);
    setAndNotify(PARAM_SWEEP_BAR_GLOW, cfg.sweep_bar_glow);
    setAndNotify(PARAM_SWEEP_SPARKS, static_cast<float>(cfg.sweep_laser_sparks) / 64.0f);
    setAndNotify(PARAM_SWEEP_SYNC, static_cast<float>(static_cast<int>(cfg.sweep_sync)) / 7.0f);

    setAndNotify(PARAM_TRAIL_STYLE, static_cast<float>(static_cast<int>(cfg.trail_style)) / 3.0f);
    setAndNotify(PARAM_TRAIL_AMOUNT, cfg.trail_amount);
    setAndNotify(PARAM_SPARK_DENSITY, cfg.spark_density);
    setAndNotify(PARAM_SPARK_SIZE, (cfg.spark_size - 0.005f) / 0.075f);
    setAndNotify(PARAM_SPARK_GRAVITY, cfg.spark_gravity * 0.5f);
    setAndNotify(PARAM_SPARK_FADE, cfg.spark_fade * 0.5f);

    setAndNotify(PARAM_BARS_DIRECTION, static_cast<float>(static_cast<int>(cfg.bars_direction)) / 4.0f);
    setAndNotify(PARAM_BAR_WIDTH, (cfg.bar_width - 0.02f) / 0.48f);
    setAndNotify(PARAM_BAR_GAP, (cfg.bar_gap - 0.02f) / 0.48f);
    setAndNotify(PARAM_BAR_SPEED, (cfg.bar_speed - 0.1f) / 4.9f);
    setAndNotify(PARAM_BARS_SYNC, static_cast<float>(static_cast<int>(cfg.bars_sync)) / 7.0f);

    setAndNotify(PARAM_SPOT_SIZE, (cfg.spot_size - 0.05f) / 0.70f);
    setAndNotify(PARAM_SPOT_RANGE, cfg.spot_move_range);
    setAndNotify(PARAM_SPOT_SPEED, (cfg.spot_move_speed - 0.1f) / 4.9f);
    setAndNotify(PARAM_SPOT_CHAOS, cfg.spot_randomness);
    setAndNotify(PARAM_SPOT_AFTERGLOW, cfg.spot_afterglow / 3.0f);
    setAndNotify(PARAM_SPOT_RIM_GLOW, cfg.spot_rim_glow);
    setAndNotify(PARAM_SPOT_WHITE, cfg.spot_white ? 1.0f : 0.0f);
    setAndNotify(PARAM_SPOT_HUE, rgbToHue01(cfg.spot_color));
    setAndNotify(PARAM_SPOT_SYNC, static_cast<float>(static_cast<int>(cfg.spot_sync)) / 7.0f);

    setAndNotify(PARAM_CANNON_RATE, (cfg.cannon_shots_per_sec - 0.5f) / 15.5f);
    setAndNotify(PARAM_CANNON_CHAOS, cfg.cannon_fire_chaos);
    setAndNotify(PARAM_CANNON_HIT_COUNT, (static_cast<float>(cfg.cannon_hit_count) - 1.0f) / 63.0f);
    setAndNotify(PARAM_CANNON_RIPPLE, cfg.cannon_ripple_intensity);
    setAndNotify(PARAM_CANNON_RIPPLE_HUE, rgbToHue01(cfg.cannon_ripple_tint));
    setAndNotify(PARAM_CANNON_SYNC, static_cast<float>(static_cast<int>(cfg.cannon_sync)) / 7.0f);

    setAndNotify(PARAM_REVEAL_ORDER, static_cast<float>(static_cast<int>(cfg.reveal_draw_order)) / 3.0f);
    setAndNotify(PARAM_REVEAL_SPEED, (cfg.reveal_pen_speed - 0.1f) / 4.9f);
    setAndNotify(PARAM_REVEAL_TAIL, cfg.reveal_tail_length);
    setAndNotify(PARAM_REVEAL_SYNC, static_cast<float>(static_cast<int>(cfg.reveal_sync)) / 7.0f);
}

// ============================================================================
// OpenGL InitGL / ProcessOpenGL / DeInitGL
// ============================================================================
FFResult FFGLLaserBridge::InitGL(const FFGLViewportStruct* vp) {
    // Save host GL bindings before creating our resources
    GLint origFbo = 0;
    GLint origTex2D = 0;
    GLint origPackPbo = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &origFbo);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &origTex2D);
    glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &origPackPbo);

    if (!m_shader.Compile(vertexShaderCode, fragmentShaderCode)) {
        DeInitGL();
        return FF_FAIL;
    }

    if (!m_quad.Initialise()) {
        DeInitGL();
        return FF_FAIL;
    }

    // Lookup all uniform locations
    m_locTexture           = m_shader.FindUniform("inputTexture");
    m_locAnalysisPass      = m_shader.FindUniform("analysisPass");
    m_locTexelSize         = m_shader.FindUniform("texelSize");
    m_locActiveMode        = m_shader.FindUniform("activeMode");
    m_locElapsedTime       = m_shader.FindUniform("elapsedTime");

    m_locShowMask          = m_shader.FindUniform("showMask");
    m_locBrightness        = m_shader.FindUniform("brightness");
    m_locContrast          = m_shader.FindUniform("contrast");
    m_locInvertMask        = m_shader.FindUniform("invertMask");
    m_locThreshold         = m_shader.FindUniform("threshold");
    m_locExtractMode       = m_shader.FindUniform("extractMode");
    m_locColorKey          = m_shader.FindUniform("colorKey");
    m_locKeyHue            = m_shader.FindUniform("keyHue");
    m_locKeyTolerance      = m_shader.FindUniform("keyTolerance");
    m_locKeyWhite          = m_shader.FindUniform("keyWhite");

    m_locSweepProgress     = m_shader.FindUniform("sweepProgress");
    m_locSweepAngle        = m_shader.FindUniform("sweepAngle");
    m_locSweepAction       = m_shader.FindUniform("sweepAction");
    m_locSweepBarGlow      = m_shader.FindUniform("sweepBarGlow");
    m_locSweepTrailLen     = m_shader.FindUniform("sweepTrailLen");
    m_locTrailStyle        = m_shader.FindUniform("trailStyle");
    m_locTrailAmount       = m_shader.FindUniform("trailAmount");
    m_locSparkDensity      = m_shader.FindUniform("sparkDensity");
    m_locSparkSize         = m_shader.FindUniform("sparkSize");
    m_locSparkGravity      = m_shader.FindUniform("sparkGravity");
    m_locSparkFade         = m_shader.FindUniform("sparkFade");

    m_locSpotCenter        = m_shader.FindUniform("spotCenter");
    m_locSpotRadius        = m_shader.FindUniform("spotRadius");
    m_locSpotRimGlow       = m_shader.FindUniform("spotRimGlow");
    m_locSpotAfterglow     = m_shader.FindUniform("spotAfterglow");
    m_locSpotColor         = m_shader.FindUniform("spotColor");
    m_locSpotTrail         = m_shader.FindUniform("spotTrail");

    m_locCannonHoleCount   = m_shader.FindUniform("cannonHoleCount");
    m_locCannonHoles       = m_shader.FindUniform("cannonHoles");
    m_locCannonRipple      = m_shader.FindUniform("cannonRipple");
    m_locCannonRippleColor = m_shader.FindUniform("cannonRippleColor");

    m_locRevealProgress    = m_shader.FindUniform("revealProgress");
    m_locRevealOrder       = m_shader.FindUniform("revealOrder");
    m_locRevealPen         = m_shader.FindUniform("revealPen");
    m_locRevealTail        = m_shader.FindUniform("revealTail");

    // Create FBO + downscale RGBA8 texture (320x180)
    glGenFramebuffers(1, &m_fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, m_fbo);

    glGenTextures(1, &m_fboTexture);
    glBindTexture(GL_TEXTURE_2D, m_fboTexture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, kAnalysisW, kAnalysisH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m_fboTexture, 0);

    // Create double-buffered asynchronous PBOs for non-blocking GPU readback
    glGenBuffers(2, m_pbos);
    m_pboWriteIdx = 0;
    m_pboPrimed = false;
    m_pboAvailable = (m_pbos[0] != 0 && m_pbos[1] != 0);
    if (m_pboAvailable) {
        for (int i = 0; i < 2; ++i) {
            glBindBuffer(GL_PIXEL_PACK_BUFFER, m_pbos[i]);
            glBufferData(GL_PIXEL_PACK_BUFFER, static_cast<GLsizeiptr>(kAnalysisBytes), nullptr, GL_STREAM_READ);
        }
    }

    // Restore host GL state cleanly
    glBindBuffer(GL_PIXEL_PACK_BUFFER, static_cast<GLuint>(origPackPbo));
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(origTex2D));
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(origFbo));

    m_lastAnalysisTime = std::chrono::steady_clock::now() - std::chrono::milliseconds(20);
    m_glInitialized = true;

    // Open transport adapters & bidirectional UDP control receiver (port 9023)
    m_directBeyondAdapter = std::make_unique<BeyondIpcAdapter>();
    m_directBeyondAdapter->open("BEYOND", 0);
    m_directWasActive = false;
    m_directOutputEnabled = false;

    m_adapter = std::make_unique<BeyondNetAdapter>();
    m_adapter->open("127.0.0.1", LASERBRIDGE_DEFAULT_DATA_PORT);

    m_controlReceiver.open(LASERBRIDGE_DEFAULT_CONTROL_PORT);

    // Start background worker thread
    m_workerRunning.store(true, std::memory_order_release);
    m_workerThread = std::thread(&FFGLLaserBridge::workerLoop, this);

    // Start Resolume Webserver Sync client (clip trigger detection + BPM fallback)
    m_syncClient.start(8080, [this](const ResolumeSyncState& state) {
        const float effBpm = m_hasHostBeatInfo.load(std::memory_order_acquire)
            ? m_hostBpm.load(std::memory_order_relaxed)
            : state.bpm;
        const float effPhase = m_hasHostBeatInfo.load(std::memory_order_acquire)
            ? m_hostBarPhase.load(std::memory_order_relaxed)
            : state.phase;
        m_engine.updateTempoAndClip(effBpm, effPhase, state.clip_triggered);
    });

    return CFFGLPlugin::InitGL(vp);
}

FFResult FFGLLaserBridge::ProcessOpenGL(ProcessOpenGLStruct* pGL) {
    if (!pGL || pGL->numInputTextures < 1 || !pGL->inputTextures || !pGL->inputTextures[0]) {
        return FF_SUCCESS;
    }
    if (!m_glInitialized) {
        return FF_SUCCESS;
    }

    const auto& inTex = *pGL->inputTextures[0];

    // Save ALL OpenGL states we might touch so Resolume's pipeline is never corrupted
    GLint origFbo = 0;
    GLint origViewport[4] = {0, 0, 0, 0};
    GLint origActiveTex = GL_TEXTURE0;
    GLint origPackPbo = 0;
    GLfloat origClearColor[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    const GLboolean origBlend = glIsEnabled(GL_BLEND);

    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &origFbo);
    glGetIntegerv(GL_VIEWPORT, origViewport);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &origActiveTex);
    glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &origPackPbo);
    glGetFloatv(GL_COLOR_CLEAR_VALUE, origClearColor);

    const auto cfg = m_configSnapshot.load();
    const auto vis = m_visualSnapshot.load();
    const int modeIdx = static_cast<int>(cfg.mode);

    // ------------------------------------------------------------------------
    // Pass 1: Synchronized Video-Side Output Pass to Resolume's Host FBO
    // ------------------------------------------------------------------------
    {
        glActiveTexture(GL_TEXTURE0);
        ScopedShaderBinding shaderBinding(m_shader.GetGLID());
        ScopedTextureBinding textureBinding(GL_TEXTURE_2D, inTex.Handle);

        glUniform1i(m_locTexture, 0);
        glUniform1i(m_locAnalysisPass, 0);
        glUniform2f(m_locTexelSize,
                    1.0f / static_cast<float>(std::max<FFUInt32>(1, inTex.Width)),
                    1.0f / static_cast<float>(std::max<FFUInt32>(1, inTex.Height)));
        glUniform1i(m_locActiveMode, modeIdx);
        glUniform1f(m_locElapsedTime, static_cast<float>(m_engine.getElapsedSeconds()));

        // Image Conditioning & Mask uniforms
        glUniform1i(m_locShowMask, cfg.show_mask ? 1 : 0);
        glUniform1f(m_locBrightness, cfg.brightness);
        glUniform1f(m_locContrast, cfg.contrast);
        glUniform1i(m_locInvertMask, cfg.invert_mask ? 1 : 0);
        glUniform1f(m_locThreshold, cfg.threshold);
        glUniform1i(m_locExtractMode, static_cast<int>(cfg.extract_from));
        glUniform1i(m_locColorKey, cfg.color_key ? 1 : 0);
        glUniform1f(m_locKeyHue, m_params[PARAM_KEY_HUE].load(std::memory_order_relaxed) * 360.0f);
        glUniform1f(m_locKeyTolerance, cfg.key_tolerance_deg);
        glUniform1i(m_locKeyWhite, cfg.key_white ? 1 : 0);

        // Sweep & Video Trail uniforms
        glUniform1f(m_locSweepProgress, vis.sweep_progress);
        glUniform1f(m_locSweepAngle, vis.sweep_angle_deg);
        glUniform1i(m_locSweepAction, vis.sweep_action);
        glUniform1f(m_locSweepBarGlow, cfg.sweep_bar_glow);
        glUniform1f(m_locSweepTrailLen, cfg.sweep_trail_length);
        glUniform1i(m_locTrailStyle, static_cast<int>(cfg.trail_style));
        glUniform1f(m_locTrailAmount, cfg.trail_amount);
        glUniform1f(m_locSparkDensity, cfg.spark_density);
        glUniform1f(m_locSparkSize, cfg.spark_size);
        glUniform1f(m_locSparkGravity, cfg.spark_gravity);
        glUniform1f(m_locSparkFade, cfg.spark_fade);

        // Spotlight uniforms
        glUniform2f(m_locSpotCenter, vis.spot_x, vis.spot_y);
        glUniform1f(m_locSpotRadius, vis.spot_radius);
        glUniform1f(m_locSpotRimGlow, cfg.spot_rim_glow);
        glUniform1f(m_locSpotAfterglow, cfg.spot_afterglow);
        if (cfg.spot_white) {
            glUniform3f(m_locSpotColor, 1.0f, 1.0f, 1.0f);
        } else {
            glUniform3f(m_locSpotColor,
                        cfg.spot_color[0] / 255.0f,
                        cfg.spot_color[1] / 255.0f,
                        cfg.spot_color[2] / 255.0f);
        }
        if (m_locSpotTrail >= 0) {
            glUniform4fv(m_locSpotTrail, 8, &vis.spot_trail[0][0]);
        }

        // Laser Cannon uniforms (up to 16 persistent holes + ripple rings)
        const int clampedHoles = std::clamp(vis.cannon_hole_count, 0, 16);
        glUniform1i(m_locCannonHoleCount, clampedHoles);
        if (m_locCannonHoles >= 0) {
            glUniform4fv(m_locCannonHoles, 16, &vis.cannon_holes[0][0]);
        }
        glUniform1f(m_locCannonRipple, cfg.cannon_ripple_intensity);
        glUniform3f(m_locCannonRippleColor,
                    cfg.cannon_ripple_tint[0] / 255.0f,
                    cfg.cannon_ripple_tint[1] / 255.0f,
                    cfg.cannon_ripple_tint[2] / 255.0f);

        // Trace Reveal uniforms
        glUniform1f(m_locRevealProgress, vis.reveal_progress);
        glUniform1i(m_locRevealOrder, vis.reveal_order);
        glUniform2f(m_locRevealPen, vis.reveal_pen_x, vis.reveal_pen_y);
        glUniform1f(m_locRevealTail, cfg.reveal_tail_length);

        m_quad.Draw();
    }

    // ------------------------------------------------------------------------
    // Pass 2: Downscaled FBO Analysis Capture + Double-Buffered Async PBO Readback
    // ------------------------------------------------------------------------
    const auto now = std::chrono::steady_clock::now();
    const double elapsed_ms = std::chrono::duration<double, std::milli>(now - m_lastAnalysisTime).count();
    if (elapsed_ms >= 8.0) { // Up to ~120 Hz pacing without stalling GPU
        m_lastAnalysisTime = now;

        glBindFramebuffer(GL_FRAMEBUFFER, m_fbo);
        glViewport(0, 0, kAnalysisW, kAnalysisH);

        glDisable(GL_BLEND);
        glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);

        {
            glActiveTexture(GL_TEXTURE0);
            ScopedShaderBinding shaderBinding(m_shader.GetGLID());
            ScopedTextureBinding textureBinding(GL_TEXTURE_2D, inTex.Handle);
            glUniform1i(m_locTexture, 0);
            glUniform1i(m_locAnalysisPass, 1);
            m_quad.Draw();
        }

        bool copiedPixels = false;

        if (m_pboAvailable) {
            const int writeIdx = m_pboWriteIdx;
            const int readIdx = 1 - m_pboWriteIdx;

            // Issue asynchronous DMA readback into current write PBO (returns immediately)
            glBindBuffer(GL_PIXEL_PACK_BUFFER, m_pbos[writeIdx]);
            glReadPixels(0, 0, kAnalysisW, kAnalysisH, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

            if (m_pboPrimed) {
                // Map the PREVIOUS frame's completed PBO (zero GPU pipeline stall)
                glBindBuffer(GL_PIXEL_PACK_BUFFER, m_pbos[readIdx]);
                const void* mapped = glMapBuffer(GL_PIXEL_PACK_BUFFER, GL_READ_ONLY);
                if (mapped) {
                    std::memcpy(m_pixelBuffers[m_glWriteIdx].data(), mapped, kAnalysisBytes);
                    glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
                    copiedPixels = true;
                } else {
                    // Graceful fallback if PBO map fails on a driver
                    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
                    glReadPixels(0, 0, kAnalysisW, kAnalysisH, GL_RGBA, GL_UNSIGNED_BYTE,
                                 m_pixelBuffers[m_glWriteIdx].data());
                    copiedPixels = true;
                }
            } else {
                // Frame 0: synchronous fallback so first frame emits immediately while priming PBO
                glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
                glReadPixels(0, 0, kAnalysisW, kAnalysisH, GL_RGBA, GL_UNSIGNED_BYTE,
                             m_pixelBuffers[m_glWriteIdx].data());
                copiedPixels = true;
                m_pboPrimed = true;
            }

            glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
            m_pboWriteIdx = readIdx;
        } else {
            // Fallback when PBO unavailable
            glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
            glReadPixels(0, 0, kAnalysisW, kAnalysisH, GL_RGBA, GL_UNSIGNED_BYTE,
                         m_pixelBuffers[m_glWriteIdx].data());
            copiedPixels = true;
        }

        if (copiedPixels) {
            std::lock_guard<std::mutex> lock(m_frameSlotMutex);
            std::swap(m_glWriteIdx, m_readyIdx);
            m_hasNewFrame = true;
            m_analysisSrcW = static_cast<uint16_t>(std::min<FFUInt32>(inTex.Width, 65535));
            m_analysisSrcH = static_cast<uint16_t>(std::min<FFUInt32>(inTex.Height, 65535));
        }
    }

    // Restore ALL saved OpenGL states cleanly
    glBindBuffer(GL_PIXEL_PACK_BUFFER, static_cast<GLuint>(origPackPbo));
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(origFbo));
    glViewport(origViewport[0], origViewport[1], origViewport[2], origViewport[3]);
    if (origBlend) glEnable(GL_BLEND); else glDisable(GL_BLEND);
    glClearColor(origClearColor[0], origClearColor[1], origClearColor[2], origClearColor[3]);
    glActiveTexture(static_cast<GLenum>(origActiveTex));

    return FF_SUCCESS;
}

void FFGLLaserBridge::stopWorkerAndAdapters() {
    // STRICT TEARDOWN ORDER (Fixes use-after-close crash!):
    // 1. Stop Resolume sync thread first
    m_syncClient.stop();

    // 2. Signal & join worker thread BEFORE touching any adapters or sockets
    if (m_workerRunning.exchange(false, std::memory_order_acq_rel)) {
        if (m_workerThread.joinable()) {
            m_workerThread.join();
        }
    } else if (m_workerThread.joinable()) {
        m_workerThread.join();
    }

    // 3. Send fail-safe blank/blackout to BEYOND if direct adapter was active, then close adapters
    if (m_directBeyondAdapter) {
        if (m_directWasActive && m_directBeyondAdapter->isConnected()) {
            m_directBeyondAdapter->blackout();
        }
        m_directBeyondAdapter->close();
        m_directBeyondAdapter.reset();
        m_directWasActive = false;
        m_directOutputEnabled = false;
    }

    if (m_adapter) {
        m_adapter->close();
        m_adapter.reset();
    }

    // 4. Close bidirectional UDP control receiver
    m_controlReceiver.close();
}

FFResult FFGLLaserBridge::DeInitGL() {
    stopWorkerAndAdapters();

    if (m_glInitialized) {
        if (m_pbos[0] != 0 || m_pbos[1] != 0) {
            glDeleteBuffers(2, m_pbos);
            m_pbos[0] = 0;
            m_pbos[1] = 0;
        }
        m_pboPrimed = false;
        m_pboAvailable = false;

        if (m_fboTexture != 0) {
            glDeleteTextures(1, &m_fboTexture);
            m_fboTexture = 0;
        }
        if (m_fbo != 0) {
            glDeleteFramebuffers(1, &m_fbo);
            m_fbo = 0;
        }

        m_shader.FreeGLResources();
        m_quad.Release();
        m_glInitialized = false;
    }

    return CFFGLPlugin::DeInitGL();
}

// ============================================================================
// Bidirectional UDP Control Receiver (Port 9023) & Live Preview / Heartbeat (Port 9022)
// ============================================================================
void FFGLLaserBridge::pollControlPort() {
    if (!m_controlReceiver.isOpen()) return;

    ControlReceiver::ReceivedMessage msg;
    // Drain up to 16 pending control datagrams per tick without blocking
    for (int iter = 0; iter < 16; ++iter) {
        if (!m_controlReceiver.pollMessage(msg)) {
            break;
        }

        if (msg.type == PacketType::HEARTBEAT) {
            if (msg.heartbeat.sender_role == 2 || msg.heartbeat.sender_role == 3) {
                m_lastDesktopHeartbeatUs.store(monotonicNowUs(), std::memory_order_release);
            }
        } else if (msg.type == PacketType::CONTROL_CMD) {
            m_lastDesktopHeartbeatUs.store(monotonicNowUs(), std::memory_order_release);
            handleControlCommand(msg.cmd);
        } else if (msg.type == PacketType::CONFIG_SYNC) {
            m_lastDesktopHeartbeatUs.store(monotonicNowUs(), std::memory_order_release);
            if (!msg.config_json.empty()) {
                handleConfigSyncJson(msg.config_json.data(), msg.config_json.size());
            }
        }
    }
}

void FFGLLaserBridge::handleControlCommand(const ControlCommandPacket& cmd) {
    const auto type = static_cast<ControlCommandType>(cmd.command);
    switch (type) {
        case ControlCommandType::ARM:
            m_params[PARAM_ARM_LASER].store(1.0f, std::memory_order_relaxed);
            RaiseParamEvent(PARAM_ARM_LASER, FF_EVENT_FLAG_VALUE);
            updateConfigFromParams();
            break;
        case ControlCommandType::DISARM:
            m_params[PARAM_ARM_LASER].store(0.0f, std::memory_order_relaxed);
            RaiseParamEvent(PARAM_ARM_LASER, FF_EVENT_FLAG_VALUE);
            updateConfigFromParams();
            break;
        case ControlCommandType::BLACKOUT_ON:
            m_params[PARAM_BLACKOUT].store(1.0f, std::memory_order_relaxed);
            RaiseParamEvent(PARAM_BLACKOUT, FF_EVENT_FLAG_VALUE);
            updateConfigFromParams();
            break;
        case ControlCommandType::BLACKOUT_OFF:
            m_params[PARAM_BLACKOUT].store(0.0f, std::memory_order_relaxed);
            RaiseParamEvent(PARAM_BLACKOUT, FF_EVENT_FLAG_VALUE);
            updateConfigFromParams();
            break;
        case ControlCommandType::FIRE_SWEEP:
            m_engine.triggerSweep();
            break;
        case ControlCommandType::RESET_TRIGGERS:
            m_engine.triggerClipReset();
            break;
        case ControlCommandType::ZONE_SELECT: {
            const uint16_t z = std::clamp<uint16_t>(cmd.target_zone, 1, 32);
            m_params[PARAM_ZONE].store(static_cast<float>(z - 1) / 31.0f, std::memory_order_relaxed);
            RaiseParamEvent(PARAM_ZONE, FF_EVENT_FLAG_VALUE);
            m_configSnapshot.modify([&](LaserBridgeConfig& cfg) {
                if (cmd.zone_count > 0) {
                    cfg.setTargetZones(cmd.zones, cmd.zone_count);
                } else {
                    cfg.setSingleZone(z);
                }
            });
            break;
        }
        case ControlCommandType::MODE_SELECT: {
            int modeIdx = 0;
            if (cmd.param_value >= 0.0f && cmd.param_value <= 1.0f && cmd.target_zone == 0) {
                modeIdx = paramToModeIndex(cmd.param_value);
            } else {
                modeIdx = std::clamp<int>(static_cast<int>(std::lround(cmd.param_value)), 0, 7);
            }
            m_params[PARAM_MODE].store(static_cast<float>(modeIdx) / 7.0f, std::memory_order_relaxed);
            RaiseParamEvent(PARAM_MODE, FF_EVENT_FLAG_VALUE);
            updateConfigFromParams();
            break;
        }
        case ControlCommandType::PARAM_OVERRIDE: {
            if (cmd.param_id < PARAM_COUNT) {
                const float clamped = std::clamp(cmd.param_value, 0.0f, 1.0f);
                m_params[cmd.param_id].store(clamped, std::memory_order_relaxed);
                RaiseParamEvent(cmd.param_id, FF_EVENT_FLAG_VALUE);
                if (cmd.param_id == PARAM_FIRE_SWEEP && clamped > 0.5f) {
                    m_engine.triggerSweep();
                }
                updateConfigFromParams();
            }
            break;
        }
        default:
            break;
    }
}

void FFGLLaserBridge::handleConfigSyncJson(const char* json_data, size_t json_len) {
    std::string text(json_data, json_len);
    detail::JsonValue root;
    std::string err;
    detail::JsonParser parser(text);
    if (!parser.parse(root, err) || !root.isObject()) {
        return;
    }

    // Accept either a wrapped preset {"config": {...}} or a direct config object {...}
    const detail::JsonValue* cfgObj = root.get("config");
    if (!cfgObj || !cfgObj->isObject()) {
        cfgObj = &root;
    }

    LaserBridgeConfig updated = m_configSnapshot.load();

    if (const auto* v = cfgObj->get("mode"); v && v->isNumber()) {
        updated.mode = static_cast<OperationalMode>(std::clamp(static_cast<int>(std::llround(v->num_val)), 0, 7));
    }
    if (const auto* v = cfgObj->get("zone"); v && v->isNumber()) {
        updated.zone = static_cast<uint16_t>(std::clamp(static_cast<int>(std::llround(v->num_val)), 1, 32));
    }
    if (const auto* tz = cfgObj->get("target_zones"); tz && tz->isArray() && !tz->arr_val.empty()) {
        uint8_t zones[16] = {};
        uint8_t zn = 0;
        for (const auto& zv : tz->arr_val) {
            if (zv.isNumber() && zn < 16) {
                int z = static_cast<int>(std::llround(zv.num_val));
                if (z >= 1 && z <= 32) zones[zn++] = static_cast<uint8_t>(z);
            }
        }
        if (zn > 0) updated.setTargetZones(zones, zn);
    }

    if (const auto* v = cfgObj->get("arm_laser"); v && v->isBool())     updated.arm_laser = v->bool_val;
    if (const auto* v = cfgObj->get("blackout"); v && v->isBool())      updated.blackout = v->bool_val;
    if (const auto* v = cfgObj->get("static_guard"); v && v->isBool())  updated.static_guard = v->bool_val;
    if (const auto* v = cfgObj->get("intensity"); v && v->isNumber())   updated.intensity = static_cast<float>(v->num_val);
    if (const auto* v = cfgObj->get("color_mode"); v && v->isNumber())  updated.color_mode = static_cast<ColorMode>(static_cast<int>(std::llround(v->num_val)));
    detail::readRgbArray(*cfgObj, "fixed_color", updated.fixed_color);
    if (const auto* v = cfgObj->get("scan_rate_kpps"); v && v->isNumber())  updated.scan_rate_kpps = static_cast<uint16_t>(std::llround(v->num_val));
    if (const auto* v = cfgObj->get("point_spacing"); v && v->isNumber())   updated.point_spacing = static_cast<float>(v->num_val);
    if (const auto* v = cfgObj->get("corner_angle_deg"); v && v->isNumber()) updated.corner_angle_deg = static_cast<float>(v->num_val);
    if (const auto* v = cfgObj->get("corner_dwell"); v && v->isNumber())    updated.corner_dwell = static_cast<uint16_t>(std::llround(v->num_val));
    if (const auto* v = cfgObj->get("blank_dwell"); v && v->isNumber())     updated.blank_dwell = static_cast<uint16_t>(std::llround(v->num_val));
    if (const auto* v = cfgObj->get("maximum_points"); v && v->isNumber())  updated.maximum_points = static_cast<uint32_t>(std::max(50.0, v->num_val));
    if (const auto* v = cfgObj->get("video_delay_ms"); v && v->isNumber())  updated.video_delay_ms = static_cast<float>(v->num_val);

    if (const auto* v = cfgObj->get("brightness"); v && v->isNumber())  updated.brightness = static_cast<float>(v->num_val);
    if (const auto* v = cfgObj->get("contrast"); v && v->isNumber())    updated.contrast = static_cast<float>(v->num_val);
    if (const auto* v = cfgObj->get("invert_mask"); v && v->isBool())   updated.invert_mask = v->bool_val;
    if (const auto* v = cfgObj->get("extract_from"); v && v->isNumber()) updated.extract_from = static_cast<ExtractionMode>(static_cast<int>(std::llround(v->num_val)));
    if (const auto* v = cfgObj->get("threshold"); v && v->isNumber())   updated.threshold = static_cast<float>(v->num_val);
    if (const auto* v = cfgObj->get("color_key"); v && v->isBool())     updated.color_key = v->bool_val;
    detail::readRgbArray(*cfgObj, "key_color", updated.key_color);
    if (const auto* v = cfgObj->get("key_tolerance_deg"); v && v->isNumber()) updated.key_tolerance_deg = static_cast<float>(v->num_val);
    if (const auto* v = cfgObj->get("key_white"); v && v->isBool())     updated.key_white = v->bool_val;
    if (const auto* v = cfgObj->get("min_shape_size"); v && v->isNumber()) updated.min_shape_size = static_cast<float>(v->num_val);
    if (const auto* v = cfgObj->get("smoothing"); v && v->isNumber())   updated.smoothing = static_cast<float>(v->num_val);
    if (const auto* v = cfgObj->get("max_shapes"); v && v->isNumber())  updated.max_shapes = static_cast<uint16_t>(std::llround(v->num_val));
    if (const auto* v = cfgObj->get("show_mask"); v && v->isBool())     updated.show_mask = v->bool_val;

    // Full GeometryTransform including 4-corner pin homography!
    if (const auto* geo = cfgObj->get("geometry"); geo && geo->isObject()) {
        detail::readTransformJson(geo, updated.geometry);
    }

    // Optional Mapping Regions (ROI)
    if (const auto* regs = cfgObj->get("regions"); regs && regs->isArray()) {
        updated.regions.clear();
        for (const auto& rv : regs->arr_val) {
            if (!rv.isObject()) continue;
            MappingRegion r;
            r.id = static_cast<uint32_t>(std::max(1, rv.getInt("id", 1)));
            r.setName(rv.getString("name", "Region").c_str());
            r.enabled = rv.getBool("enabled", true);
            r.x = rv.getFloat("x", 0.0f);
            r.y = rv.getFloat("y", 0.0f);
            r.w = rv.getFloat("w", 1.0f);
            r.h = rv.getFloat("h", 1.0f);
            r.target_zone = static_cast<uint16_t>(std::clamp(rv.getInt("target_zone", 0), 0, 32));
            r.clampValues();
            updated.regions.push_back(r);
        }
    }

    updated.clampAndSanitize();
    m_configSnapshot.store(updated);
    syncParamsFromConfig(updated);
}

void FFGLLaserBridge::sendPreviewPacket(const uint8_t* rgba320x180, uint32_t frame_index) {
    if (!rgba320x180 || !m_adapter || !m_adapter->isConnected()) return;

    const uint64_t nowUs = monotonicNowUs();
    if (nowUs - m_lastPreviewSentUs < 50000ULL) { // ~20 FPS throttle (50ms)
        return;
    }
    m_lastPreviewSentUs = nowUs;

    m_adapter->sendPreviewFrame(rgba320x180, kAnalysisW, kAnalysisH,
                                frame_index, kPreviewW, kPreviewH, true);
}

void FFGLLaserBridge::sendHeartbeatPacket(const LaserBridgeConfig& cfg) {
    if (!m_adapter || !m_adapter->isConnected()) return;

    const uint64_t nowUs = monotonicNowUs();
    if (nowUs - m_lastHeartbeatSentUs < 500000ULL) { // Every 500ms
        return;
    }
    m_lastHeartbeatSentUs = nowUs;

    const uint16_t flags = static_cast<uint16_t>(
        (cfg.arm_laser ? 0x01 : 0x00) | (cfg.blackout ? 0x02 : 0x00));
    m_adapter->sendHeartbeat(1 /* FFGL Plugin */, LASERBRIDGE_DEFAULT_CONTROL_PORT, flags);
}

// ============================================================================
// Synchronized Visual State Bridge (LaserBridgeEngine::ShaderVisualState -> GLSL)
// ============================================================================
void FFGLLaserBridge::updateVisualStateFromEngine() {
    const ShaderVisualState svs = m_engine.getShaderVisualState();
    PluginVideoVisualState vis{};

    // 1. Sweep state (exact plane/progress/angle/action from SweepMode)
    vis.sweep_progress  = svs.sweep_progress;
    vis.sweep_angle_deg = svs.sweep_angle_deg;
    vis.sweep_action    = svs.sweep_action;

    // 2. Spotlight state + cooling phosphor afterglow trail (up to 8 trail rings)
    vis.spot_x      = svs.spot_x;
    vis.spot_y      = svs.spot_y;
    vis.spot_radius = svs.spot_radius;
    const int trailN = std::clamp(svs.spot_trail_count, 0, 8);
    for (int i = 0; i < trailN; ++i) {
        const auto& tp = svs.spot_trail[i];
        vis.spot_trail[i][0] = tp.x;
        vis.spot_trail[i][1] = tp.y;
        vis.spot_trail[i][2] = tp.radius;
        const float alpha = (svs.spot_afterglow > 0.01f)
            ? std::clamp(1.0f - tp.age_sec / svs.spot_afterglow, 0.0f, 1.0f)
            : 0.0f;
        vis.spot_trail[i][3] = alpha;
    }

    // 3. Laser Cannon persistent blast holes (latest 16 passed as GLSL vec4 array)
    const int totalHoles = std::clamp(svs.cannon_hole_count, 0, ShaderVisualState::kMaxCannonHoles);
    const int startHole = std::max(0, totalHoles - 16);
    vis.cannon_hole_count = totalHoles - startHole;
    for (int i = 0; i < vis.cannon_hole_count; ++i) {
        const auto& h = svs.cannon_holes[startHole + i];
        vis.cannon_holes[i][0] = h.x;
        vis.cannon_holes[i][1] = h.y;
        vis.cannon_holes[i][2] = h.radius;
        vis.cannon_holes[i][3] = std::clamp(h.age_sec * 1.4f, 0.0f, 1.0f);
    }

    // 4. Trace Reveal progressive wipe + exact hot laser pen coordinates
    vis.reveal_progress = svs.reveal_progress;
    vis.reveal_pen_x    = svs.reveal_pen_x;
    vis.reveal_pen_y    = svs.reveal_pen_y;
    vis.reveal_order    = svs.reveal_draw_order;

    m_visualSnapshot.store(vis);
}

// ============================================================================
// Dedicated Background Processing & Dual-Stream Worker Loop
// ============================================================================
void FFGLLaserBridge::workerLoop() {
    LaserFrame laserFrame;
    laserFrame.points.reserve(4096);

    LaserBridgeConfig activeCfg = m_configSnapshot.load();
    uint64_t cfgVersion = 0;

    while (m_workerRunning.load(std::memory_order_acquire)) {
        // 1. Poll non-blocking UDP control port 9023 from Desktop Studio
        pollControlPort();

        // 2. Pull latest thread-safe config snapshot (zero race with UI/GL thread)
        if (m_configSnapshot.loadIfChanged(activeCfg, cfgVersion)) {
            m_engine.setConfig(activeCfg);
        }

        // 3. Emit periodic heartbeat to Desktop Studio on UDP:9022
        sendHeartbeatPacket(activeCfg);

        // 4. Grab newest zero-alloc triple-buffered video frame from GL thread
        bool hasFrame = false;
        uint16_t srcW = kAnalysisW;
        uint16_t srcH = kAnalysisH;
        {
            std::lock_guard<std::mutex> lock(m_frameSlotMutex);
            if (m_hasNewFrame) {
                std::swap(m_workerReadIdx, m_readyIdx);
                m_hasNewFrame = false;
                srcW = m_analysisSrcW;
                srcH = m_analysisSrcH;
                hasFrame = true;
            }
        }

        const bool gridFreeRun = (!hasFrame && activeCfg.mode == OperationalMode::Grid);

        if (hasFrame || gridFreeRun) {
            const uint8_t* pixels = m_pixelBuffers[m_workerReadIdx].data();

            if (hasFrame) {
                MaskExtractor::ImageBuffer img{};
                img.data = pixels;
                img.width = kAnalysisW;
                img.height = kAnalysisH;
                img.channels = 4;
                img.stride = kAnalysisW * 4;
                m_engine.processFrame(&img, laserFrame);
            } else {
                m_engine.processFrame(nullptr, laserFrame);
            }

            laserFrame.source_width = srcW;
            laserFrame.source_height = srcH;
            laserFrame.mode = activeCfg.mode;
            laserFrame.blackout = activeCfg.blackout;
            laserFrame.setZones(activeCfg.target_zones, activeCfg.target_zone_count);

            // Sync zero-drift video shader state directly from LaserBridgeEngine
            updateVisualStateFromEngine();

            // 5. Dual-Stream Routing Policy:
            //    - ALWAYS stream laser frames + throttled 120x68 RGB preview frames to Desktop Studio (UDP:9022)
            //    - When Desktop Studio heartbeat is active (< 2.5s old), Desktop Studio owns BEYOND output
            //      so we do NOT double-send via m_directBeyondAdapter.
            //    - When Desktop Studio is offline, direct BEYOND IPC runs cleanly (strictly fail-closed).
            if (m_adapter && m_adapter->isConnected()) {
                m_adapter->setStaticGuardFlag(activeCfg.static_guard);
                m_adapter->sendFrame(laserFrame);
            }
            if (hasFrame) {
                sendPreviewPacket(pixels, laserFrame.frame_index);
            }

            const uint64_t nowUs = monotonicNowUs();
            const uint64_t lastStudioUs = m_lastDesktopHeartbeatUs.load(std::memory_order_acquire);
            const bool desktopStudioOwnsBeyond = (lastStudioUs > 0 && (nowUs - lastStudioUs) < 2500000ULL);

            if (!desktopStudioOwnsBeyond) {
                if (m_directBeyondAdapter && m_directBeyondAdapter->isConnected()) {
                    const bool wantOutput = activeCfg.arm_laser && !activeCfg.blackout;
                    if (wantOutput != m_directOutputEnabled) {
                        if (wantOutput) {
                            m_directBeyondAdapter->setLaserOutputEnabled(true);
                        } else {
                            m_directBeyondAdapter->blackout();
                        }
                        m_directOutputEnabled = wantOutput;
                    }
                    m_directBeyondAdapter->sendFrame(laserFrame);
                    m_directWasActive = true;
                }
            } else if (m_directWasActive) {
                // Clean handoff to Desktop Studio: emit blank locally and release direct control
                if (m_directBeyondAdapter && m_directBeyondAdapter->isConnected()) {
                    m_directBeyondAdapter->sendBlankFrame(activeCfg.zone);
                }
                m_directWasActive = false;
                m_directOutputEnabled = false;
            }
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
}
