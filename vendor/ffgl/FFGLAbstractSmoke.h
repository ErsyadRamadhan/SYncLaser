#pragma once
#include "FFGLSDK.h"
#include <chrono>
#include <cmath>
#include <algorithm>

struct BeamEnvelope
{
    enum State { IDLE, ATTACK, DECAY };
    State state = IDLE;
    float level = 0.0f;
    float attackElapsed = 0.0f;
    float attackStartLevel = 0.0f;

    void Trigger(float attackTime)
    {
        if (attackTime <= 0.01f)
        {
            level = 1.0f;
            state = DECAY;
        }
        else
        {
            state = ATTACK;
            attackElapsed = 0.0f;
            attackStartLevel = level;
        }
    }

    void Update(float dt, float attackTime, float decayTime)
    {
        if (state == ATTACK)
        {
            attackElapsed += dt;
            float dur = (attackTime < 0.005f) ? 0.005f : attackTime;
            float progress = attackElapsed / dur;
            if (progress >= 1.0f)
            {
                level = 1.0f;
                state = DECAY;
            }
            else
            {
                level = attackStartLevel + (1.0f - attackStartLevel) * progress;
            }
        }
        else if (state == DECAY)
        {
            float dur = (decayTime < 0.02f) ? 0.02f : decayTime;
            float lambda = 3.0f / dur; // ~95% drop over decayTime
            level *= std::exp(-lambda * dt);
            if (level < 0.001f)
            {
                level = 0.0f;
                state = IDLE;
            }
        }
    }
};

class FFGLAbstractSmoke : public CFFGLPlugin
{
public:
    FFGLAbstractSmoke(bool isEffect = false);

    // CFFGLPlugin overrides
    FFResult InitGL(const FFGLViewportStruct* vp) override;
    FFResult ProcessOpenGL(ProcessOpenGLStruct* pGL) override;
    FFResult DeInitGL() override;

    FFResult SetFloatParameter(unsigned int dwIndex, float value) override;
    float GetFloatParameter(unsigned int index) override;
    char* GetParameterDisplay(unsigned int index) override;

private:
    bool m_isEffect;

    // Parameters storage (supports up to 64 parameters)
    float m_params[64];

    // Flash Envelopes for Left, Center, Right beams
    BeamEnvelope m_envLeft;
    BeamEnvelope m_envCenter;
    BeamEnvelope m_envRight;

    // High resolution time tracking
    double m_elapsedTime = 0.0;
    std::chrono::high_resolution_clock::time_point m_lastTime;

    ffglex::FFGLShader shader;
    ffglex::FFGLScreenQuad quad;

    // Uniform locations
    GLint loc_time = -1;
    GLint loc_resolution = -1;
    GLint loc_inputTexture = -1;
    GLint loc_isEffect = -1;

    GLint loc_flashLeft = -1;
    GLint loc_flashCenter = -1;
    GLint loc_flashRight = -1;

    GLint loc_bgColor = -1;
    GLint loc_smokeColor = -1;
    GLint loc_flashColor = -1;

    GLint loc_smokeScale = -1;
    GLint loc_smokeOffsetX = -1;
    GLint loc_smokeOffsetY = -1;
    GLint loc_smokeDensity = -1;
    GLint loc_smokeSoftness = -1;
    GLint loc_smokeBrightness = -1;
    GLint loc_smokeContrast = -1;
    GLint loc_smokeSwirl = -1;
    GLint loc_smokeSpeed = -1;
    GLint loc_windX = -1;
    GLint loc_windY = -1;

    GLint loc_beamWidth = -1;
    GLint loc_beamSoftness = -1;
    GLint loc_beamOriginY = -1;
    GLint loc_flashIntensity = -1;
    GLint loc_volumetricScattering = -1;
    GLint loc_strobeRate = -1;

    char m_displayBuffer[64];
};
