#include "FFGLAbstractSmoke.h"
#include <cstdio>
#include <chrono>
#include <cmath>
#include <algorithm>

using namespace ffglex;

enum ParamType : FFUInt32
{
    // 1. Flash Triggers (Buttons)
    PT_FLASH_LEFT_TRIG = 0,
    PT_FLASH_CENTER_TRIG,
    PT_FLASH_RIGHT_TRIG,

    // 2. Flash Static / Hold Controls
    PT_STATIC_MASTER,
    PT_STATIC_LEFT,
    PT_STATIC_CENTER,
    PT_STATIC_RIGHT,

    // 3. Flash Timing Envelopes (Seconds)
    PT_FLASH_FADE_IN,
    PT_FLASH_FADE_OUT,

    // 4. Background Color (4-element RGBA)
    PT_BG_RED,
    PT_BG_GREEN,
    PT_BG_BLUE,
    PT_BG_ALPHA,

    // 5. Smoke Color (4-element RGBA)
    PT_SMOKE_RED,
    PT_SMOKE_GREEN,
    PT_SMOKE_BLUE,
    PT_SMOKE_ALPHA,

    // 6. Flash Color (4-element RGBA)
    PT_FLASH_RED,
    PT_FLASH_GREEN,
    PT_FLASH_BLUE,
    PT_FLASH_ALPHA,

    // 7. Smoke Shape
    PT_SMOKE_SCALE,
    PT_SMOKE_OFFSET_X,
    PT_SMOKE_OFFSET_Y,

    // 8. Smoke Shading & Density
    PT_SMOKE_DENSITY,
    PT_SMOKE_SOFTNESS,
    PT_SMOKE_BRIGHTNESS,
    PT_SMOKE_CONTRAST,

    // 9. Smoke Dynamics & Wind
    PT_SMOKE_SWIRL,
    PT_SMOKE_SPEED,
    PT_WIND_X,
    PT_WIND_Y,

    // 10. Flash Beam Optics
    PT_BEAM_WIDTH,
    PT_BEAM_SOFTNESS,
    PT_BEAM_ORIGIN_Y,
    PT_FLASH_POWER,
    PT_VOLUMETRIC_GLOW,
    PT_STROBE_RATE,

    PARAM_COUNT
};

#ifdef BUILD_EFFECT
static CFFGLPluginInfo PluginInfo(
    PluginFactory< FFGLAbstractSmoke >,
    "AS02",
    "Abstract Smoke Effect",
    2, 1, 1, 0,
    FF_EFFECT,
    "Abstract Smoke with 3 Isolated Flashes & Color Pickers",
    "Antigravity"
);
#else
static CFFGLPluginInfo PluginInfo(
    PluginFactory< FFGLAbstractSmoke >,
    "AS01",
    "Abstract Smoke",
    2, 1, 1, 0,
    FF_SOURCE,
    "Abstract Smoke with 3 Isolated Flashes & Color Pickers",
    "Antigravity"
);
#endif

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

uniform float u_time;
uniform vec2 u_resolution;
uniform sampler2D u_inputTexture;
uniform int u_isEffect;

uniform float flashLeft;
uniform float flashCenter;
uniform float flashRight;

uniform vec4 backgroundColor;
uniform vec4 smokeColor;
uniform vec4 flashColor;

uniform float smokeScale;
uniform float smokeOffsetX;
uniform float smokeOffsetY;
uniform float smokeDensity;
uniform float smokeSoftness;
uniform float smokeBrightness;
uniform float smokeContrast;
uniform float smokeSwirl;
uniform float smokeSpeed;
uniform float windX;
uniform float windY;

uniform float beamWidth;
uniform float beamSoftness;
uniform float beamOriginY;
uniform float flashIntensity;
uniform float volumetricScattering;
uniform float strobeRate;

float hash(vec2 p) {
    p = fract(p * vec2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return fract(p.x * p.y);
}

float noise(vec2 p) {
    vec2 i = floor(p);
    vec2 f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    float a = hash(i);
    float b = hash(i + vec2(1.0, 0.0));
    float c = hash(i + vec2(0.0, 1.0));
    float d = hash(i + vec2(1.0, 1.0));
    return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
}

float fbm(vec2 p) {
    float v = 0.0;
    float a = 0.5;
    mat2 rot = mat2(0.8, 0.6, -0.6, 0.8);
    for (int i = 0; i < 5; i++) {
        v += a * noise(p);
        p = rot * p * 2.05 + vec2(0.25, 0.35);
        a *= 0.5;
    }
    return v;
}

float getSmokeRaw(vec2 p, float t, float swirl) {
    vec2 q = vec2(fbm(p + vec2(0.0, -t * 0.35)),
                  fbm(p + vec2(1.7, -t * 0.28)));
                  
    vec2 r = vec2(fbm(p + swirl * 2.2 * q + vec2(1.3, 9.1) - vec2(0.0, t * 0.2)),
                  fbm(p + swirl * 2.2 * q + vec2(8.5, 2.4) - vec2(0.0, t * 0.15)));
                  
    return fbm(p + swirl * 2.2 * r);
}

void main() {
    float aspect = u_resolution.x / max(u_resolution.y, 1.0);
    vec2 uvAspect = vec2((uv.x - 0.5) * aspect + 0.5, uv.y);
    
    vec2 p = (uvAspect - vec2(0.5 * aspect, 0.5) - vec2(smokeOffsetX * aspect, smokeOffsetY)) * smokeScale;
    
    float t = u_time * smokeSpeed;
    p += vec2(windX, windY) * t;
    
    float f = getSmokeRaw(p, t, smokeSwirl);
    
    // Balanced threshold & feathering for vivid contrast with the background
    float threshold = mix(0.65, 0.25, smokeDensity);
    float feather = mix(0.03, 0.35, smokeSoftness);
    float rawSmoke = smoothstep(threshold - feather, threshold + feather, f);
    float smokeAlpha = clamp(pow(rawSmoke, smokeContrast), 0.0, 1.0);
    
    // 3D normal for light scattering
    vec2 eps = vec2(0.02, 0.0);
    float fX = getSmokeRaw(p + eps.xy, t, smokeSwirl);
    float fY = getSmokeRaw(p + eps.yx, t, smokeSwirl);
    vec3 normal = normalize(vec3(-(fX - f) * 8.0, -(fY - f) * 8.0, 0.45));
    
    vec3 ambientLight = normalize(vec3(0.0, 0.5, 0.85));
    float diffuse = clamp(dot(normal, ambientLight), 0.0, 1.0);
    float rim = pow(1.0 - max(0.0, normal.z), 2.0);
    float shade = 0.35 + 0.65 * diffuse + 0.20 * rim;
    
    vec3 litSmoke = smokeColor.rgb * shade * smokeBrightness;
    
    // Strobe rate
    float totL = flashLeft;
    float totC = flashCenter;
    float totR = flashRight;
    if (strobeRate > 0.1) {
        float strobe = step(0.45, fract(u_time * strobeRate));
        totL *= mix(1.0, strobe, step(0.01, totL));
        totC *= mix(1.0, strobe, step(0.01, totC));
        totR *= mix(1.0, strobe, step(0.01, totR));
    }
    
    // --- ACCURATE SPATIAL STAGE BEAMS (Left / Center / Right) ---
    float x = uv.x;
    float y = uv.y;
    
    // 1. LEFT BEAM: Focused on x ~ 0.18, hard gate at x < 0.45
    vec2 posL = vec2(0.18, beamOriginY);
    float centerL = mix(0.20, 0.16, y);
    float spreadL = beamWidth * mix(0.18, 0.28, (1.0 - y));
    float dXL = abs(x - centerL);
    float shapeL = smoothstep(spreadL, spreadL * beamSoftness, dXL);
    float gateL = smoothstep(0.46, 0.32, x); // Complete blackout toward center/right
    float vertL = 1.0 / (max(0.08, abs(posL.y - y)) * 1.6 + 0.4);
    float flareL = 0.35 / (length(vec2(x, y) - posL) * 5.0 + 0.15);
    float beamL = totL * (shapeL * vertL * 1.8 + flareL) * gateL;
    
    // 2. CENTER BEAM: Focused on x ~ 0.50, hard bilateral gates at [0.22, 0.78]
    vec2 posC = vec2(0.50, beamOriginY);
    float centerC = 0.50;
    float spreadC = beamWidth * mix(0.18, 0.30, (1.0 - y));
    float dXC = abs(x - centerC);
    float shapeC = smoothstep(spreadC, spreadC * beamSoftness, dXC);
    float gateC = smoothstep(0.22, 0.35, x) * smoothstep(0.78, 0.65, x); // Complete blackout toward sides
    float vertC = 1.0 / (max(0.08, abs(posC.y - y)) * 1.6 + 0.4);
    float flareC = 0.35 / (length(vec2(x, y) - posC) * 5.0 + 0.15);
    float beamC = totC * (shapeC * vertC * 1.8 + flareC) * gateC;
    
    // 3. RIGHT BEAM: Focused on x ~ 0.82, hard gate at x > 0.55
    vec2 posR = vec2(0.82, beamOriginY);
    float centerR = mix(0.80, 0.84, y);
    float spreadR = beamWidth * mix(0.18, 0.28, (1.0 - y));
    float dXR = abs(x - centerR);
    float shapeR = smoothstep(spreadR, spreadR * beamSoftness, dXR);
    float gateR = smoothstep(0.54, 0.68, x); // Complete blackout toward center/left
    float vertR = 1.0 / (max(0.08, abs(posR.y - y)) * 1.6 + 0.4);
    float flareR = 0.35 / (length(vec2(x, y) - posR) * 5.0 + 0.15);
    float beamR = totR * (shapeR * vertR * 1.8 + flareR) * gateR;
    
    float totalBeam = (beamL + beamC + beamR) * flashIntensity;
    
    // Volumetric lighting: illuminates smoke with 3D normal scattering + ambient haze
    float flashSmokeLight = totalBeam * smokeAlpha * (0.8 + 1.2 * diffuse) * volumetricScattering;
    float flashAirLight = totalBeam * 0.15;
    vec3 flashLight = flashColor.rgb * flashColor.a * (flashSmokeLight + flashAirLight);
    
    // --- BACKGROUND COMPOSITING ---
    vec3 baseBg;
    if (u_isEffect == 1) {
        vec4 inTex = texture(u_inputTexture, uv);
        // Underlay background color on transparent areas, and blend with bgAlpha
        vec3 clipUnderlay = mix(backgroundColor.rgb, inTex.rgb, inTex.a);
        baseBg = mix(clipUnderlay, backgroundColor.rgb, backgroundColor.a * (1.0 - inTex.a * 0.5));
    } else {
        baseBg = backgroundColor.rgb;
    }
    
    // Final composite
    float effSmokeAlpha = smokeAlpha * smokeColor.a;
    vec3 visual = mix(baseBg, litSmoke, effSmokeAlpha) + flashLight;
    
    if (u_isEffect == 0) {
        float outAlpha = clamp(backgroundColor.a + effSmokeAlpha + totalBeam * 0.5, 0.0, 1.0);
        fragColor = vec4(visual, outAlpha);
    } else {
        vec4 inTex = texture(u_inputTexture, uv);
        float outAlpha = clamp(max(inTex.a, backgroundColor.a) + effSmokeAlpha + totalBeam * 0.5, 0.0, 1.0);
        fragColor = vec4(visual, outAlpha);
    }
}
)";

FFGLAbstractSmoke::FFGLAbstractSmoke(bool isEffect) :
#ifdef BUILD_EFFECT
    m_isEffect(true)
#else
    m_isEffect(false)
#endif
{
    if (m_isEffect) {
        SetMinInputs(1);
        SetMaxInputs(1);
    } else {
        SetMinInputs(0);
        SetMaxInputs(0);
    }

    // Default parameter initialization
    for (int i = 0; i < 64; i++) {
        m_params[i] = 0.0f;
    }

    // 1. Flash Triggers (Buttons)
    SetParamInfof(PT_FLASH_LEFT_TRIG, "Flash Left (Trig)", FF_TYPE_EVENT);
    SetParamInfof(PT_FLASH_CENTER_TRIG, "Flash Center (Trig)", FF_TYPE_EVENT);
    SetParamInfof(PT_FLASH_RIGHT_TRIG, "Flash Right (Trig)", FF_TYPE_EVENT);

    // 2. Flash Static / Hold Sliders
    m_params[PT_STATIC_MASTER] = 0.0f;
    m_params[PT_STATIC_LEFT] = 0.0f;
    m_params[PT_STATIC_CENTER] = 0.0f;
    m_params[PT_STATIC_RIGHT] = 0.0f;
    SetParamInfof(PT_STATIC_MASTER, "Flash Static (Master)", FF_TYPE_STANDARD);
    SetParamInfof(PT_STATIC_LEFT, "Left Static", FF_TYPE_STANDARD);
    SetParamInfof(PT_STATIC_CENTER, "Center Static", FF_TYPE_STANDARD);
    SetParamInfof(PT_STATIC_RIGHT, "Right Static", FF_TYPE_STANDARD);

    // 3. Flash Envelopes (Fade In & Fade Out Times)
    m_params[PT_FLASH_FADE_IN] = 0.0f; // 0.00s default (instant punch)
    m_params[PT_FLASH_FADE_OUT] = (0.5f - 0.05f) / (5.0f - 0.05f); // 0.50s default
    SetParamInfof(PT_FLASH_FADE_IN, "Flash Fade In (Sec)", FF_TYPE_STANDARD);
    SetParamInfof(PT_FLASH_FADE_OUT, "Flash Fade Out (Sec)", FF_TYPE_STANDARD);

    // 4. Background Color (4-element RGBA, Default Black)
    m_params[PT_BG_RED] = 0.0f;
    m_params[PT_BG_GREEN] = 0.0f;
    m_params[PT_BG_BLUE] = 0.0f;
    m_params[PT_BG_ALPHA] = m_isEffect ? 0.0f : 1.0f;
    SetParamInfof(PT_BG_RED, "BG Red", FF_TYPE_RED);
    SetParamInfof(PT_BG_GREEN, "BG Green", FF_TYPE_GREEN);
    SetParamInfof(PT_BG_BLUE, "BG Blue", FF_TYPE_BLUE);
    SetParamInfof(PT_BG_ALPHA, "BG Alpha", FF_TYPE_ALPHA);

    // 5. Smoke Color (4-element RGBA, Default White)
    m_params[PT_SMOKE_RED] = 1.0f;
    m_params[PT_SMOKE_GREEN] = 1.0f;
    m_params[PT_SMOKE_BLUE] = 1.0f;
    m_params[PT_SMOKE_ALPHA] = 1.0f;
    SetParamInfof(PT_SMOKE_RED, "Smoke Red", FF_TYPE_RED);
    SetParamInfof(PT_SMOKE_GREEN, "Smoke Green", FF_TYPE_GREEN);
    SetParamInfof(PT_SMOKE_BLUE, "Smoke Blue", FF_TYPE_BLUE);
    SetParamInfof(PT_SMOKE_ALPHA, "Smoke Alpha", FF_TYPE_ALPHA);

    // 6. Flash Color (4-element RGBA, Default White)
    m_params[PT_FLASH_RED] = 1.0f;
    m_params[PT_FLASH_GREEN] = 1.0f;
    m_params[PT_FLASH_BLUE] = 1.0f;
    m_params[PT_FLASH_ALPHA] = 1.0f;
    SetParamInfof(PT_FLASH_RED, "Flash Red", FF_TYPE_RED);
    SetParamInfof(PT_FLASH_GREEN, "Flash Green", FF_TYPE_GREEN);
    SetParamInfof(PT_FLASH_BLUE, "Flash Blue", FF_TYPE_BLUE);
    SetParamInfof(PT_FLASH_ALPHA, "Flash Alpha", FF_TYPE_ALPHA);

    // 7. Smoke Shape
    m_params[PT_SMOKE_SCALE] = (1.8f - 0.3f) / (6.0f - 0.3f);
    SetParamInfof(PT_SMOKE_SCALE, "Smoke Scale", FF_TYPE_STANDARD);

    m_params[PT_SMOKE_OFFSET_X] = 0.5f;
    m_params[PT_SMOKE_OFFSET_Y] = 0.5f;
    SetParamInfof(PT_SMOKE_OFFSET_X, "Offset X", FF_TYPE_XPOS);
    SetParamInfof(PT_SMOKE_OFFSET_Y, "Offset Y", FF_TYPE_YPOS);

    // 8. Smoke Shading & Density
    m_params[PT_SMOKE_DENSITY] = 0.50f;
    SetParamInfof(PT_SMOKE_DENSITY, "Smoke Density", FF_TYPE_STANDARD);

    m_params[PT_SMOKE_SOFTNESS] = 0.35f;
    SetParamInfof(PT_SMOKE_SOFTNESS, "Smoke Softness", FF_TYPE_STANDARD);

    m_params[PT_SMOKE_BRIGHTNESS] = 0.40f;
    SetParamInfof(PT_SMOKE_BRIGHTNESS, "Brightness", FF_TYPE_BRIGHTNESS);

    m_params[PT_SMOKE_CONTRAST] = 0.38f;
    SetParamInfof(PT_SMOKE_CONTRAST, "Contrast", FF_TYPE_STANDARD);

    // 9. Smoke Dynamics & Wind
    m_params[PT_SMOKE_SWIRL] = 0.45f;
    SetParamInfof(PT_SMOKE_SWIRL, "Swirl", FF_TYPE_STANDARD);

    m_params[PT_SMOKE_SPEED] = (0.5f / 3.0f);
    SetParamInfof(PT_SMOKE_SPEED, "Motion Speed", FF_TYPE_STANDARD);

    m_params[PT_WIND_X] = 0.5f;
    m_params[PT_WIND_Y] = 0.55f;
    SetParamInfof(PT_WIND_X, "Wind Drift X", FF_TYPE_STANDARD);
    SetParamInfof(PT_WIND_Y, "Wind Rise Y", FF_TYPE_STANDARD);

    // 10. Flash Stage Optics
    m_params[PT_BEAM_WIDTH] = (0.75f - 0.1f) / (2.0f - 0.1f);
    SetParamInfof(PT_BEAM_WIDTH, "Beam Width", FF_TYPE_STANDARD);

    m_params[PT_BEAM_SOFTNESS] = 0.35f;
    SetParamInfof(PT_BEAM_SOFTNESS, "Beam Softness", FF_TYPE_STANDARD);

    m_params[PT_BEAM_ORIGIN_Y] = (1.05f / 1.5f);
    SetParamInfof(PT_BEAM_ORIGIN_Y, "Light Height Y", FF_TYPE_STANDARD);

    m_params[PT_FLASH_POWER] = (3.2f - 0.5f) / (8.0f - 0.5f);
    SetParamInfof(PT_FLASH_POWER, "Flash Power", FF_TYPE_STANDARD);

    m_params[PT_VOLUMETRIC_GLOW] = (1.8f / 4.0f);
    SetParamInfof(PT_VOLUMETRIC_GLOW, "Volumetric Glow", FF_TYPE_STANDARD);

    m_params[PT_STROBE_RATE] = 0.0f;
    SetParamInfof(PT_STROBE_RATE, "Strobe Rate (Hz)", FF_TYPE_STANDARD);

    m_lastTime = std::chrono::high_resolution_clock::now();
}

FFResult FFGLAbstractSmoke::InitGL(const FFGLViewportStruct* vp)
{
    if (!shader.Compile(vertexShaderCode, fragmentShaderCode))
    {
        DeInitGL();
        return FF_FAIL;
    }
    if (!quad.Initialise())
    {
        DeInitGL();
        return FF_FAIL;
    }

    ScopedShaderBinding shaderBinding(shader.GetGLID());

    loc_time = shader.FindUniform("u_time");
    loc_resolution = shader.FindUniform("u_resolution");
    loc_inputTexture = shader.FindUniform("u_inputTexture");
    loc_isEffect = shader.FindUniform("u_isEffect");

    loc_flashLeft = shader.FindUniform("flashLeft");
    loc_flashCenter = shader.FindUniform("flashCenter");
    loc_flashRight = shader.FindUniform("flashRight");

    loc_bgColor = shader.FindUniform("backgroundColor");
    loc_smokeColor = shader.FindUniform("smokeColor");
    loc_flashColor = shader.FindUniform("flashColor");

    loc_smokeScale = shader.FindUniform("smokeScale");
    loc_smokeOffsetX = shader.FindUniform("smokeOffsetX");
    loc_smokeOffsetY = shader.FindUniform("smokeOffsetY");
    loc_smokeDensity = shader.FindUniform("smokeDensity");
    loc_smokeSoftness = shader.FindUniform("smokeSoftness");
    loc_smokeBrightness = shader.FindUniform("smokeBrightness");
    loc_smokeContrast = shader.FindUniform("smokeContrast");
    loc_smokeSwirl = shader.FindUniform("smokeSwirl");
    loc_smokeSpeed = shader.FindUniform("smokeSpeed");
    loc_windX = shader.FindUniform("windX");
    loc_windY = shader.FindUniform("windY");

    loc_beamWidth = shader.FindUniform("beamWidth");
    loc_beamSoftness = shader.FindUniform("beamSoftness");
    loc_beamOriginY = shader.FindUniform("beamOriginY");
    loc_flashIntensity = shader.FindUniform("flashIntensity");
    loc_volumetricScattering = shader.FindUniform("volumetricScattering");
    loc_strobeRate = shader.FindUniform("strobeRate");

    return CFFGLPlugin::InitGL(vp);
}

FFResult FFGLAbstractSmoke::ProcessOpenGL(ProcessOpenGLStruct* pGL)
{
    if (pGL->numInputTextures < GetMinInputs())
        return FF_FAIL;

    // Time delta calculation
    auto now = std::chrono::high_resolution_clock::now();
    std::chrono::duration<double> dt = now - m_lastTime;
    m_lastTime = now;
    double deltaSec = dt.count();
    if (deltaSec > 0.1) deltaSec = 0.1;
    if (deltaSec < 0.0) deltaSec = 0.0;
    m_elapsedTime += deltaSec;

    // Envelope update
    float fadeInSec = m_params[PT_FLASH_FADE_IN] * 3.0f;
    float fadeOutSec = 0.05f + m_params[PT_FLASH_FADE_OUT] * 4.95f;

    m_envLeft.Update((float)deltaSec, fadeInSec, fadeOutSec);
    m_envCenter.Update((float)deltaSec, fadeInSec, fadeOutSec);
    m_envRight.Update((float)deltaSec, fadeInSec, fadeOutSec);

    // Static / hold level combinations
    float staticMaster = m_params[PT_STATIC_MASTER];
    float finalLeft = std::clamp(std::max(m_envLeft.level, std::max(m_params[PT_STATIC_LEFT], staticMaster)), 0.0f, 1.0f);
    float finalCenter = std::clamp(std::max(m_envCenter.level, std::max(m_params[PT_STATIC_CENTER], staticMaster)), 0.0f, 1.0f);
    float finalRight = std::clamp(std::max(m_envRight.level, std::max(m_params[PT_STATIC_RIGHT], staticMaster)), 0.0f, 1.0f);

    ScopedShaderBinding shaderBinding(shader.GetGLID());

    glUniform1f(loc_time, (float)m_elapsedTime);
    glUniform2f(loc_resolution, (float)currentViewport.width, (float)currentViewport.height);
    glUniform1i(loc_isEffect, m_isEffect ? 1 : 0);

    glUniform1f(loc_flashLeft, finalLeft);
    glUniform1f(loc_flashCenter, finalCenter);
    glUniform1f(loc_flashRight, finalRight);

    glUniform4f(loc_bgColor, m_params[PT_BG_RED], m_params[PT_BG_GREEN], m_params[PT_BG_BLUE], m_params[PT_BG_ALPHA]);
    glUniform4f(loc_smokeColor, m_params[PT_SMOKE_RED], m_params[PT_SMOKE_GREEN], m_params[PT_SMOKE_BLUE], m_params[PT_SMOKE_ALPHA]);
    glUniform4f(loc_flashColor, m_params[PT_FLASH_RED], m_params[PT_FLASH_GREEN], m_params[PT_FLASH_BLUE], m_params[PT_FLASH_ALPHA]);

    // Range mappings
    float scale = 0.3f + m_params[PT_SMOKE_SCALE] * (6.0f - 0.3f);
    float offX = (m_params[PT_SMOKE_OFFSET_X] - 0.5f) * 4.0f;
    float offY = (m_params[PT_SMOKE_OFFSET_Y] - 0.5f) * 4.0f;
    float density = m_params[PT_SMOKE_DENSITY];
    float softness = m_params[PT_SMOKE_SOFTNESS];
    float brightness = m_params[PT_SMOKE_BRIGHTNESS] * 3.0f;
    float contrast = 0.3f + m_params[PT_SMOKE_CONTRAST] * (3.5f - 0.3f);
    float swirl = m_params[PT_SMOKE_SWIRL] * 3.0f;
    float speed = m_params[PT_SMOKE_SPEED] * 3.0f;
    float windX = (m_params[PT_WIND_X] - 0.5f) * 4.0f;
    float windY = (m_params[PT_WIND_Y] - 0.5f) * 4.0f;

    float beamW = 0.1f + m_params[PT_BEAM_WIDTH] * (2.0f - 0.1f);
    float beamSoft = 0.05f + m_params[PT_BEAM_SOFTNESS] * 0.90f;
    float beamY = m_params[PT_BEAM_ORIGIN_Y] * 1.5f;
    float flashP = 0.5f + m_params[PT_FLASH_POWER] * (8.0f - 0.5f);
    float glow = m_params[PT_VOLUMETRIC_GLOW] * 4.0f;
    float strobe = m_params[PT_STROBE_RATE] * 30.0f;

    glUniform1f(loc_smokeScale, scale);
    glUniform1f(loc_smokeOffsetX, offX);
    glUniform1f(loc_smokeOffsetY, offY);
    glUniform1f(loc_smokeDensity, density);
    glUniform1f(loc_smokeSoftness, softness);
    glUniform1f(loc_smokeBrightness, brightness);
    glUniform1f(loc_smokeContrast, contrast);
    glUniform1f(loc_smokeSwirl, swirl);
    glUniform1f(loc_smokeSpeed, speed);
    glUniform1f(loc_windX, windX);
    glUniform1f(loc_windY, windY);

    glUniform1f(loc_beamWidth, beamW);
    glUniform1f(loc_beamSoftness, beamSoft);
    glUniform1f(loc_beamOriginY, beamY);
    glUniform1f(loc_flashIntensity, flashP);
    glUniform1f(loc_volumetricScattering, glow);
    glUniform1f(loc_strobeRate, strobe);

    if (m_isEffect && pGL->numInputTextures > 0 && pGL->inputTextures[0] != nullptr)
    {
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, pGL->inputTextures[0]->Handle);
        glUniform1i(loc_inputTexture, 0);
    }

    quad.Draw();

    if (m_isEffect)
    {
        glBindTexture(GL_TEXTURE_2D, 0);
    }

    return FF_SUCCESS;
}

FFResult FFGLAbstractSmoke::DeInitGL()
{
    shader.FreeGLResources();
    quad.Release();
    return FF_SUCCESS;
}

FFResult FFGLAbstractSmoke::SetFloatParameter(unsigned int dwIndex, float value)
{
    if (dwIndex >= PARAM_COUNT)
        return FF_FAIL;

    float fadeInSec = m_params[PT_FLASH_FADE_IN] * 3.0f;

    if (dwIndex == PT_FLASH_LEFT_TRIG)
    {
        if (value > 0.5f) m_envLeft.Trigger(fadeInSec);
        return FF_SUCCESS;
    }
    if (dwIndex == PT_FLASH_CENTER_TRIG)
    {
        if (value > 0.5f) m_envCenter.Trigger(fadeInSec);
        return FF_SUCCESS;
    }
    if (dwIndex == PT_FLASH_RIGHT_TRIG)
    {
        if (value > 0.5f) m_envRight.Trigger(fadeInSec);
        return FF_SUCCESS;
    }

    m_params[dwIndex] = value;
    return FF_SUCCESS;
}

float FFGLAbstractSmoke::GetFloatParameter(unsigned int index)
{
    if (index >= PARAM_COUNT)
        return 0.0f;

    return m_params[index];
}

char* FFGLAbstractSmoke::GetParameterDisplay(unsigned int index)
{
    if (index >= PARAM_COUNT)
        return nullptr;

    if (index == PT_FLASH_FADE_IN)
    {
        float sec = m_params[PT_FLASH_FADE_IN] * 3.0f;
        snprintf(m_displayBuffer, sizeof(m_displayBuffer), "%.2f s", sec);
        return m_displayBuffer;
    }
    if (index == PT_FLASH_FADE_OUT)
    {
        float sec = 0.05f + m_params[PT_FLASH_FADE_OUT] * 4.95f;
        snprintf(m_displayBuffer, sizeof(m_displayBuffer), "%.2f s", sec);
        return m_displayBuffer;
    }
    if (index == PT_STATIC_MASTER || index == PT_STATIC_LEFT || index == PT_STATIC_CENTER || index == PT_STATIC_RIGHT)
    {
        int pct = (int)(m_params[index] * 100.0f + 0.5f);
        snprintf(m_displayBuffer, sizeof(m_displayBuffer), "%d %%", pct);
        return m_displayBuffer;
    }
    if (index == PT_STROBE_RATE)
    {
        float hz = m_params[PT_STROBE_RATE] * 30.0f;
        if (hz < 0.1f) return (char*)"Off";
        snprintf(m_displayBuffer, sizeof(m_displayBuffer), "%.1f Hz", hz);
        return m_displayBuffer;
    }
    if (index == PT_SMOKE_SPEED)
    {
        float spd = m_params[PT_SMOKE_SPEED] * 3.0f;
        snprintf(m_displayBuffer, sizeof(m_displayBuffer), "%.2f x", spd);
        return m_displayBuffer;
    }

    return CFFGLPlugin::GetParameterDisplay(index);
}
