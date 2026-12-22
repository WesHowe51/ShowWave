// Show Wave - RF-inspired wave-interference synthesizer for Akai MPC standalone
// By Wesley Howe. Built with the Akai MPC Plugin Builder SDK 1.2 (MIT).
//
// SPDX-License-Identifier: MIT
//
// Version: 1.0.0 (4-char ID: ShWv)
//
// Signal path (per voice, up to 8 voices polyphonic or 1 voice mono):
//   Phase-aligned PolyBLEP falling sawtooth + 50% square blend (Wave Blend)
//   -> Exact phase-locked fundamental cancellation (Carrier Suppress: 0% full f0 -> 100% pure DSB-SC)
//   -> Gentle spectral-tilt low-pass (Harmonics)
//   -> Per-voice amp envelope (Attack / Release, sustain pedal CC64 aware)
//   -> Push-pull through-zero variable delay (4-point cubic Hermite, center 16 ms, +/- Delay Depth)
//      with per-voice Phase LFO (Phase Rate, Phase Shape, Voice Spread),
//      Sum / Invert Polarity, and soft-clipped bipolar comb Feedback (-85% .. +85%)
//   -> Constant-power voice stereo panning (Stereo Spread)
//   -> Polyphonic 1/sqrt(active) smooth gain scaling
// Post-sum stereo:
//   -> Sweeping stereo TPT SVF bandpass formant (Center Freq, Width Q 0.3..12.0,
//      Sweep Depth, Sweep Rate, Sweep Shape incl. Stepped S&H, Filter Mix)
//   -> Swell (CC11) -> Output level (dB) -> stereo DC blocker -> transparent soft safety limiter

#include "mpc_plugin.h"
#include "dsp/adsr.h"
#include "dsp/onepole.h"
#include "dsp/smoother.h"
#include "dsp/math.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

using namespace mpc::dsp;

namespace {

// 4-point cubic Hermite delay line. Allocates ONLY in prepare().
class CubicDelayLine
{
public:
    void prepare(int maxDelaySamples)
    {
        int size = 32;
        while (size < maxDelaySamples + 8) size <<= 1;
        buf_.assign((size_t)size, 0.0f);
        mask_ = size - 1;
        maxDelay_ = maxDelaySamples;
        w_ = 0;
    }

    void reset()
    {
        if (!buf_.empty()) std::memset(buf_.data(), 0, buf_.size() * sizeof(float));
        w_ = 0;
    }

    inline void write(float x)
    {
        buf_[(size_t)w_] = x;
        w_ = (w_ + 1) & mask_;
    }

    // Fractional delay in samples (clamped safely to [2, maxDelay_ - 2]).
    inline float readCubic(float delaySamples) const
    {
        if (delaySamples < 2.0f) delaySamples = 2.0f;
        const float hi = (float)(maxDelay_ - 2);
        if (delaySamples > hi) delaySamples = hi;

        const float r = (float)w_ - delaySamples;
        const int i1 = (int)std::floor(r);
        const float frac = r - (float)i1;

        const float y0 = buf_[(size_t)((i1 - 1) & mask_)];
        const float y1 = buf_[(size_t)( i1      & mask_)];
        const float y2 = buf_[(size_t)((i1 + 1) & mask_)];
        const float y3 = buf_[(size_t)((i1 + 2) & mask_)];

        // Catmull-Rom / cubic Hermite interpolation
        const float c0 = y1;
        const float c1 = 0.5f * (y2 - y0);
        const float c2 = y0 - 2.5f * y1 + 2.0f * y2 - 0.5f * y3;
        const float c3 = 0.5f * (y3 - y0) + 1.5f * (y1 - y2);
        return ((c3 * frac + c2) * frac + c1) * frac + c0;
    }

private:
    std::vector<float> buf_;
    int mask_ = 0;
    int maxDelay_ = 0;
    int w_ = 0;
};

// Phase-aligned PolyBLEP falling saw + 50% square oscillator with exact f0 carrier suppression.
// Both falling saw (1 - 2*ph) and square (+1 for ph < 0.5, -1 for ph >= 0.5) have positive
// sin(2*pi*k*ph) harmonic series, so blending them is phase-coherent and subtracting
// suppress * fundAmp * sin(2*pi*ph) cleanly cancels the fundamental (DSB-SC / missing fundamental).
class CarrierOsc
{
public:
    void setSampleRate(double sr)
    {
        sr_ = (float)sr;
        setFrequency(hz_);
    }

    void setFrequency(float hz)
    {
        hz_ = hz;
        dt_ = hz / sr_;
        if (dt_ > 0.48f) dt_ = 0.48f;
        if (dt_ < 0.0f)  dt_ = 0.0f;
    }

    void resetPhase(float ph = 0.0f)
    {
        ph_ = ph - std::floor(ph);
    }

    inline float process(float waveBlend, float carrierSuppress)
    {
        const float t = ph_;
        const float dt = dt_;

        // PolyBLEP rising saw = (2*t - 1) - polyBlep(t, dt); falling saw = -rising saw
        const float saw = (1.0f - 2.0f * t) + polyBlep(t, dt);

        // PolyBLEP 50% square (+1 on [0, 0.5), -1 on [0.5, 1))
        float sq = (t < 0.5f) ? 1.0f : -1.0f;
        sq += polyBlep(t, dt);
        float t2 = t + 0.5f;
        if (t2 >= 1.0f) t2 -= 1.0f;
        sq -= polyBlep(t2, dt);

        // Normalize square amplitude to 0.65 so loudness is balanced across Wave Blend
        constexpr float kSqScale = 0.65f;
        const float raw = (1.0f - waveBlend) * saw + waveBlend * (kSqScale * sq);

        // Exact fundamental amplitude of raw:
        //   saw fundamental = (2/pi) * sin(2*pi*t)
        //   sq  fundamental = (4/pi) * sin(2*pi*t)
        constexpr float kTwoOverPi = 0.6366197723675813f;
        const float fundAmp = ((1.0f - waveBlend) + waveBlend * (2.0f * kSqScale)) * kTwoOverPi;

        float out = raw;
        if (carrierSuppress > 0.0f)
            out -= carrierSuppress * fundAmp * std::sin(kTwoPi * t);

        ph_ += dt;
        if (ph_ >= 1.0f) ph_ -= 1.0f;
        return out;
    }

private:
    static inline float polyBlep(float t, float dt)
    {
        if (dt <= 0.0f) return 0.0f;
        if (t < dt)
        {
            const float x = t / dt;
            return x + x - x * x - 1.0f;
        }
        if (t > 1.0f - dt)
        {
            const float x = (t - 1.0f) / dt;
            return x * x + x + x + 1.0f;
        }
        return 0.0f;
    }

    float sr_ = 44100.0f;
    float hz_ = 220.0f;
    float dt_ = 220.0f / 44100.0f;
    float ph_ = 0.0f;
};

// Cytomic / Andy Simper TPT State Variable Bandpass Filter with direct Q (0.3 .. 12.0).
// Unity peak gain at center frequency (bp = k * v1), unconditionally stable under fast modulation.
class TptBandpass
{
public:
    void setSampleRate(double sr)
    {
        sr_ = (float)sr;
        maxFc_ = 0.42f * sr_;
        set(950.0f, 0.85f);
    }

    void reset() { ic1eq_ = ic2eq_ = 0.0f; }

    void set(float cutoffHz, float q)
    {
        cutoffHz = clamp(cutoffHz, 40.0f, maxFc_);
        q = clamp(q, 0.3f, 12.0f);
        const float g = std::tan(kPi * cutoffHz / sr_);
        k_ = 1.0f / q;
        a1_ = 1.0f / (1.0f + g * (g + k_));
        a2_ = g * a1_;
        a3_ = g * a2_;
        // Gentle presence compensation for narrow Q without risking clipping
        makeup_ = std::pow(q, 0.12f);
    }

    inline float process(float x)
    {
        const float v3 = x - ic2eq_;
        const float v1 = a1_ * ic1eq_ + a2_ * v3;
        const float v2 = ic2eq_ + a2_ * ic1eq_ + a3_ * v3;
        ic1eq_ = 2.0f * v1 - ic1eq_;
        ic2eq_ = 2.0f * v2 - ic2eq_;
        return k_ * v1 * makeup_;
    }

private:
    float sr_ = 44100.0f;
    float maxFc_ = 18500.0f;
    float k_ = 1.0f, a1_ = 0.0f, a2_ = 0.0f, a3_ = 0.0f, makeup_ = 1.0f;
    float ic1eq_ = 0.0f, ic2eq_ = 0.0f;
};

// v0.2: continuous saw with a softened wrap. The ramp runs over 0..kSawRampStart, then a
// raised-cosine (0.5 * (1 + cos)) returns smoothly to the start value over the last 5 %.
constexpr float kSawRampStart = 0.95f;

inline float softSawUp(float ph)
{
    if (ph < kSawRampStart) return -1.0f + 2.0f * ph / kSawRampStart;          // -1 -> +1
    const float t = (ph - kSawRampStart) / (1.0f - kSawRampStart);            // 0 -> 1
    return -1.0f + 2.0f * 0.5f * (1.0f + std::cos(kPi * t));                   // +1 -> -1
}

// v0.2 one-shot sweep: phase runs 0 -> 1 once and clamps at 1 (no wrap-back).
inline float evalSweepOneShot(int shape, float ph, float heldSample)
{
    if (ph > 1.0f) ph = 1.0f;
    switch (shape)
    {
        case 1: // Triangle: one arch, ends at 0
            return (ph < 0.25f) ? (4.0f * ph) : (ph < 0.75f ? (2.0f - 4.0f * ph) : (4.0f * ph - 4.0f));
        case 2: // Saw Up: -1 -> +1, holds +1
            return 2.0f * ph - 1.0f;
        case 3: // Saw Down: +1 -> -1, holds -1
            return 1.0f - 2.0f * ph;
        case 4: // Square: +1 for the first half, holds -1
            return (ph < 0.5f) ? 1.0f : -1.0f;
        case 5: // Stepped
            return heldSample;
        default: // Sine: one cycle, ends at 0
            return std::sin(kTwoPi * ph);
    }
}

inline float evalLfo4(int shape, float ph)
{
    switch (shape)
    {
        case 1: // Triangle
            return (ph < 0.25f) ? (4.0f * ph) : (ph < 0.75f ? (2.0f - 4.0f * ph) : (4.0f * ph - 4.0f));
        case 2: // Saw (v0.2: softened wrap)
            return softSawUp(ph);
        case 3: // Square
            return (ph < 0.5f) ? 1.0f : -1.0f;
        default: // Sine
            return std::sin(kTwoPi * ph);
    }
}

inline float evalLfo6(int shape, float ph, float heldSample)
{
    switch (shape)
    {
        case 1: // Triangle
            return (ph < 0.25f) ? (4.0f * ph) : (ph < 0.75f ? (2.0f - 4.0f * ph) : (4.0f * ph - 4.0f));
        case 2: // Saw Up (v0.2: softened wrap)
            return softSawUp(ph);
        case 3: // Saw Down (v0.2: softened wrap)
            return -softSawUp(ph);
        case 4: // Square
            return (ph < 0.5f) ? 1.0f : -1.0f;
        case 5: // Stepped (Sample & Hold)
            return heldSample;
        default: // Sine
            return std::sin(kTwoPi * ph);
    }
}

} // namespace

class ShowWave : public mpc::Plugin
{
public:
    // Order must match addParam() calls. Param 0 (Wave Blend) is nudged on prepare and is harmless.
    enum Params
    {
        // Page 1: CARRIER
        kWaveBlend, kCarrierSuppress, kHarmonics, kStereoSpread,
        kAttack, kRelease, kOutput,
        // Page 2: PHASE
        kDelayDepth, kPhaseRate, kPhaseShape, kVoiceSpread,
        kPolarity, kFeedback,
        // Page 3: BANDPASS
        kCenterFreq, kWidthQ, kSweepDepth, kSweepRate,
        kSweepShape, kFilterMix,
        // Page 4: MIDI
        kPolyphonic, kCc1Wheel, kCc74, kCc76,
        kSwell, kBendRange,
        // v0.2 additions
        kVibRate, kVibDepth, kSweepMode, kGlide,
        // Page Reset buttons (momentary, self-resetting)
        kResetCarrier, kResetPhase, kResetBandpass, kResetMidi,
        kNumParams
    };

    static mpc::PluginInfo makeInfo()
    {
        mpc::PluginInfo i;
        i.name = "Show Wave";
        i.vendor = "Wes Howe";
        i.uniqueId = MPC_FOURCC('S', 'h', 'W', 'v');   // matches "uid" in plugin.json
        i.version = 1000;                              // 1.0.0
        i.isInstrument = true;
        i.numInputs = 0;
        i.numOutputs = 2;
        i.tailSamples = 44100 * 6;                     // up to 5s release + delay tail
        return i;
    }

    ShowWave() : mpc::Plugin(makeInfo())
    {
        using namespace mpc;
        // Page 1: CARRIER
        addParam(floatParam ("wave",   "Wave Blend",       0.0f, 100.0f,   45.0f, "%",  0));
        addParam(floatParam ("csupp",  "Carrier Suppress", 0.0f, 100.0f,  100.0f, "%",  0));
        addParam(floatParam ("harm",   "Harmonics",       10.0f, 100.0f,   80.0f, "%",  0));
        addParam(floatParam ("spread", "Stereo Spread",    0.0f, 100.0f,   60.0f, "%",  0));
        addParam(logParam   ("atk",    "Attack",           1.0f, 3000.0f, 250.0f, "ms", 0));
        addParam(logParam   ("rel",    "Release",         10.0f, 5000.0f, 800.0f, "ms", 0));
        addParam(floatParam ("out",    "Output",         -24.0f,    6.0f,  -6.0f, "dB", 1));

        // Page 2: PHASE
        addParam(floatParam ("ddepth",   "Delay Depth",    0.0f,  15.0f,  3.5f,  "ms", 1));
        addParam(logParam   ("prate",    "Phase Rate",     0.02f, 12.0f,  0.30f, "Hz", 2));
        addParam(choiceParam("pshape",   "Phase Shape",    {"Sine", "Triangle", "Saw", "Square"}, 0));
        addParam(floatParam ("vspread",  "Voice Spread",   0.0f, 100.0f, 35.0f,  "%",  0));
        addParam(boolParam  ("polarity", "Polarity",       true));   // On = Invert (through-zero null), Off = Sum
        addParam(floatParam ("fb",       "Feedback",     -85.0f,  85.0f, 15.0f,  "%",  0));

        // Page 3: BANDPASS
        addParam(logParam   ("cfreq",  "Center Freq",     80.0f, 8000.0f, 950.0f, "Hz", 0));
        addParam(logParam   ("widthq", "Width (Q)",        0.3f,   12.0f,   0.85f, "",  2));
        addParam(floatParam ("sdepth", "Sweep Depth",      0.0f,  100.0f,  65.0f, "%",  0));
        addParam(logParam   ("srate",  "Sweep Rate",       0.02f,  15.0f,   0.18f,"Hz", 2));
        addParam(choiceParam("sshape", "Sweep Shape",      {"Sine", "Triangle", "Saw Up", "Saw Down", "Square", "Stepped"}, 0));
        addParam(floatParam ("fmix",   "Filter Mix",       0.0f,  100.0f,  85.0f, "%",  0));

        // Page 4: MIDI
        { mpc::Param p = mpc::boolParam  ("poly",  "Polyphonic", true); p.automatable = false; addParam(p); }
        { mpc::Param p = mpc::choiceParam("cc1",   "CC1 Wheel",  {"Off", "Center Freq", "Sweep Depth", "Sweep+Phase"}, 1); p.automatable = false; addParam(p); }
        { mpc::Param p = mpc::boolParam  ("cc74",  "CC74",       true); p.automatable = false; addParam(p); }
        { mpc::Param p = mpc::boolParam  ("cc76",  "CC76",       true); p.automatable = false; addParam(p); }
        addParam(floatParam("swell", "Swell CC11", 0.0f, 100.0f, 100.0f, "%",  0));
        { mpc::Param p = mpc::choiceParam("bend", "Bend Range", {"Off", "1", "2", "3", "4", "5", "6", "7", "8", "9", "10", "11", "12"}, 2); p.automatable = false; addParam(p); }   // v0.4: 13-position jump switch like CC1 Wheel

        // v0.2
        addParam(floatParam("vrate", "Vib Rate",  0.0f, 12.0f, 0.0f, "Hz", 1));        // 0.1 Hz steps, 0 = Off
        addParam(floatParam("vdepth","Vib Depth", 0.0f, 12.0f, 0.5f, "st", 1, 0.5f));  // gentle taper, fine at 0.1-1 st
        addParam(boolParam ("smode", "Sweep Mode", false));                            // Off = Continuous, On = One-Shot
        addParam(floatParam("glide", "Glide",     0.0f, 2000.0f, 0.0f, "ms", 0, 0.3f)); // mono portamento, 0 = Off

        // Page Reset buttons
        { mpc::Param p = mpc::boolParam("reset_carrier",  "Reset CARRIER",  false); p.automatable = false; addParam(p); }
        { mpc::Param p = mpc::boolParam("reset_phase",    "Reset PHASE",    false); p.automatable = false; addParam(p); }
        { mpc::Param p = mpc::boolParam("reset_bandpass", "Reset BANDPASS", false); p.automatable = false; addParam(p); }
        { mpc::Param p = mpc::boolParam("reset_midi",     "Reset MIDI",     false); p.automatable = false; addParam(p); }

        if (numParams() != kNumParams)
            mpc::log("ShowWave: parameter count mismatch (%d vs %d)", numParams(), (int)kNumParams);
    }

    ~ShowWave() override
    {
        quit_.store(true);
        if (notifier_.joinable()) notifier_.join();
    }

    void prepare(double sampleRate, int /*maxBlockSize*/) override
    {
        sr_ = (float)sampleRate;
        const int maxDelaySamples = (int)(0.038f * sr_) + 16; // 38 ms max (center 16 ms +/- 15 ms = 31 ms)
        for (int v = 0; v < kMaxVoices; ++v)
        {
            Voice& vc = voices_[(size_t)v];
            vc.osc.setSampleRate(sampleRate);
            vc.tiltLp.setCutoff(8000.0f, sampleRate);
            vc.env.setSampleRate(sampleRate);
            vc.delay.prepare(maxDelaySamples);
            vc.fbLp.setCutoff(5500.0f, sampleRate);
            vc.fbHp.setCutoff(35.0f, sampleRate);
            vc.bp.setSampleRate(sampleRate);
        }
        bpL_.setSampleRate(sampleRate);
        bpR_.setSampleRate(sampleRate);
        dcL_.prepare(sampleRate, 10.0f);
        dcR_.prepare(sampleRate, 10.0f);

        polyGainSm_.setTime(20.0f, sampleRate);
        swellSm_.setTime(15.0f, sampleRate);
        outSm_.setTime(10.0f, sampleRate);
        depthSm_.setTime(25.0f, sampleRate);
        mixSm_.setTime(15.0f, sampleRate);

        // Smooth anti-click slew coefficients at sample/control rate
        phaseSlewCoef_ = 1.0f - std::exp(-1.0f / (0.003f * sr_));           // ~3 ms per-sample slew for Saw/Square phase LFO
        sweepSlewCoef_ = 1.0f - std::exp(-(float)kCtrl / (0.005f * sr_));   // ~5 ms at control rate for Square/Stepped BP LFO

        if (!notifier_.joinable())
            notifier_ = std::thread([this] { notifierLoop(); });
        reset();
    }

    void reset() override
    {
        for (int v = 0; v < kMaxVoices; ++v)
        {
            Voice& vc = voices_[(size_t)v];
            vc.osc.resetPhase(0.0f);
            vc.tiltLp.reset();
            vc.env.reset();
            vc.delay.reset();
            vc.fbLp.reset();
            vc.fbHp.reset();
            vc.note = -1;
            vc.held = false;
            vc.sustained = false;
            vc.vel = 1.0f;
            vc.age = 0;
            vc.lfoPhase = (float)v * 0.125f;
            vc.lfoSmooth = 0.0f;
            vc.lastComb = 0.0f;
            vc.bp.reset();
            vc.sweepPhase = 0.0f;
            vc.sweepSH = nextRand();
            vc.pitch = 60.0f;
        }
        vibPhase_ = 0.0f;
        monoPitchValid_ = false;
        bpL_.reset(); bpR_.reset();
        dcL_.reset(); dcR_.reset();
        monoNumHeld_ = 0;
        sustainDown_ = false;
        bend_ = 0.0f;
        ageCtr_ = 0;
        ctrlCtr_ = 0;
        sweepPhase_ = 0.0f;
        sweepSmooth_ = 0.0f;
        shRng_ = 0x51A7C0DEu;
        shValue_ = 0.0f;
        polyGainSm_.snap(1.0f);
        swellSm_.snap(get(kSwell) * 0.01f);
        outSm_.snap(dbToGain(get(kOutput)));
        depthSm_.snap(get(kDelayDepth));
        mixSm_.snap(get(kFilterMix) * 0.01f);
    }

    // v0.2: show "Off" for Vib Rate = 0 and Glide = 0
    bool formatValue(int index, float plainValue, std::string& out) override
    {
        if ((index == kVibRate || index == kGlide) && plainValue < (index == kVibRate ? 0.05f : 0.5f))
        {
            out = "Off";
            return true;
        }
        return false;
    }

    void parameterChanged(int index, float plainValue) override
    {
        // Delay Depth snaps to 0.1 ms steps cleanly
        if (index == kDelayDepth && !snappingDepth_)
        {
            const float q = std::round(plainValue * 10.0f) / 10.0f;
            if (std::fabs(q - plainValue) > 0.002f)
            {
                snappingDepth_ = true;
                set(kDelayDepth, q);
                snappingDepth_ = false;
            }
            return;
        }
        if (index == kVibRate && !snappingVib_)
        {
            const float q = std::round(plainValue * 10.0f) / 10.0f;
            if (std::fabs(q - plainValue) > 0.002f)
            {
                snappingVib_ = true;
                set(kVibRate, q);
                snappingVib_ = false;
            }
            return;
        }
        if (index >= kResetCarrier && index <= kResetMidi && plainValue >= 0.5f)
            resetPending_[(size_t)(index - kResetCarrier)].store(true, std::memory_order_release);
    }

    void process(mpc::ProcessContext& ctx) override
    {
        applyPendingResets();
        readParams();

        int pos = 0;
        for (int e = 0; e < ctx.numMidiEvents; ++e)
        {
            const mpc::MidiEvent& ev = ctx.midi[e];
            const int off = ev.sampleOffset < ctx.numFrames ? ev.sampleOffset : ctx.numFrames;
            if (off > pos) { renderBlock(ctx, pos, off); pos = off; }
            handleMidi(ev);
        }
        renderBlock(ctx, pos, ctx.numFrames);
    }

private:
    static constexpr int kMaxVoices = 8;
    static constexpr int kMaxMonoHeld = 16;
    static constexpr int kCtrl = 16;
    static constexpr int kMaxTracked = 64;   // v0.2: 33 params (was 32: Reset MIDI at index 32 overflowed)
    static constexpr float kCenterDelayMs = 16.0f;

    struct Voice
    {
        CarrierOsc osc;
        OnePoleLP tiltLp;
        ADSR env;
        CubicDelayLine delay;
        OnePoleLP fbLp;
        OnePoleHP fbHp;
        int note = -1;
        bool held = false;
        bool sustained = false;
        float vel = 1.0f;
        uint32_t age = 0;
        float lfoPhase = 0.0f;
        float lfoSmooth = 0.0f;
        float lastComb = 0.0f;
        // v0.2
        TptBandpass bp;          // per-voice bandpass (One-Shot sweep)
        float sweepPhase = 0.0f; // per-voice one-shot sweep phase (clamped at 1)
        float sweepSH = 0.0f;    // per-voice Stepped value for one-shot
        float pitch = 60.0f;     // current sounding pitch in semitones (mono glide)
    };

    struct P
    {
        float waveBlend, carrierSuppress, harmonics, stereoSpread;
        float attack, release, outGain;
        float delayDepthMs, phaseRate, voiceSpread, feedback;
        int phaseShape;
        bool polarityInvert;
        float centerFreq, widthQ, sweepDepth, sweepRate, filterMix;
        int sweepShape;
        bool polyphonic;
        int cc1Mode;
        bool cc74On, cc76On;
        float swell, bendRange;
        float vibRate, vibDepth, glideMs;
        bool sweepOneShot;
    } p_{};

    void readParams()
    {
        p_.waveBlend       = get(kWaveBlend) * 0.01f;
        p_.carrierSuppress = get(kCarrierSuppress) * 0.01f;
        p_.harmonics       = get(kHarmonics) * 0.01f;
        p_.stereoSpread    = get(kStereoSpread) * 0.01f;
        p_.attack          = get(kAttack);
        p_.release         = get(kRelease);
        p_.outGain         = dbToGain(get(kOutput));

        p_.delayDepthMs    = std::round(get(kDelayDepth) * 10.0f) / 10.0f;
        p_.phaseRate       = get(kPhaseRate);
        p_.phaseShape      = getInt(kPhaseShape);
        p_.voiceSpread     = get(kVoiceSpread) * 0.01f;
        p_.polarityInvert  = getBool(kPolarity);
        p_.feedback        = get(kFeedback) * 0.01f;

        p_.centerFreq      = get(kCenterFreq);
        p_.widthQ          = get(kWidthQ);
        p_.sweepDepth      = get(kSweepDepth) * 0.01f;
        p_.sweepRate       = get(kSweepRate);
        p_.sweepShape      = getInt(kSweepShape);
        p_.filterMix       = get(kFilterMix) * 0.01f;

        const bool wantPoly = getBool(kPolyphonic);
        if (wantPoly != p_.polyphonic)
            switchPolyMode(wantPoly);
        p_.polyphonic      = wantPoly;

        p_.cc1Mode         = getInt(kCc1Wheel);
        p_.cc74On          = getBool(kCc74);
        p_.cc76On          = getBool(kCc76);
        p_.swell           = get(kSwell) * 0.01f;
        p_.bendRange       = (float)getInt(kBendRange);   // exact integer semitone step
        p_.vibRate         = std::round(get(kVibRate) * 10.0f) / 10.0f;
        p_.vibDepth        = get(kVibDepth);
        p_.sweepOneShot    = getBool(kSweepMode);
        p_.glideMs         = get(kGlide);

        for (int v = 0; v < kMaxVoices; ++v)
            voices_[(size_t)v].env.set(p_.attack, 30.0f, 1.0f, p_.release);

        swellSm_.setTarget(p_.swell);
        outSm_.setTarget(p_.outGain);
        depthSm_.setTarget(p_.delayDepthMs);
        mixSm_.setTarget(p_.filterMix);
    }

    void switchPolyMode(bool wantPoly)
    {
        if (!wantPoly)
        {
            // Poly -> Mono: keep loudest active voice in slot 0, release others
            int best = -1;
            float bestLvl = -1.0f;
            for (int v = 0; v < kMaxVoices; ++v)
            {
                if (voices_[(size_t)v].env.isActive() && voices_[(size_t)v].env.level() > bestLvl)
                {
                    bestLvl = voices_[(size_t)v].env.level();
                    best = v;
                }
            }
            if (best > 0)
            {
                voices_[0].note = voices_[(size_t)best].note;
                voices_[0].held = voices_[(size_t)best].held;
                voices_[0].sustained = voices_[(size_t)best].sustained;
                voices_[0].vel = voices_[(size_t)best].vel;
                voices_[0].env = voices_[(size_t)best].env;
            }
            for (int v = 1; v < kMaxVoices; ++v)
            {
                voices_[(size_t)v].held = false;
                voices_[(size_t)v].sustained = false;
                voices_[(size_t)v].env.noteOff();
            }
            monoNumHeld_ = 0;
            if (voices_[0].held && voices_[0].note >= 0)
                monoHeld_[monoNumHeld_++] = voices_[0].note;
        }
        else
        {
            monoNumHeld_ = 0;
        }
    }

    void setParamFromCc(int idx, float norm01)
    {
        norm01 = clamp(norm01, 0.0f, 1.0f);
        setNormalised(idx, norm01);
        hostDirty_[(size_t)idx].store(true, std::memory_order_release);
    }

    void handleMidi(const mpc::MidiEvent& ev)
    {
        if (ev.isNoteOn())
        {
            noteOn(ev.note(), (float)ev.velocity() / 127.0f);
        }
        else if (ev.isNoteOff())
        {
            noteOff(ev.note());
        }
        else if (ev.isPitchBend())
        {
            bend_ = (float)ev.pitchBend() / 8192.0f;
        }
        else if (ev.isController())
        {
            const int cc = ev.controller();
            const float norm = (float)ev.controllerValue() / 127.0f;
            if (cc == 1)
            {
                if (p_.cc1Mode == 1)
                    setParamFromCc(kCenterFreq, norm);
                else if (p_.cc1Mode == 2)
                    setParamFromCc(kSweepDepth, norm);
                else if (p_.cc1Mode == 3)
                {
                    setParamFromCc(kSweepDepth, norm);
                    setParamFromCc(kDelayDepth, norm);
                }
                readParams();
            }
            else if (cc == 74 && p_.cc74On)
            {
                setParamFromCc(kWidthQ, norm);
                readParams();
            }
            else if (cc == 76 && p_.cc76On)
            {
                setParamFromCc(kSweepRate, norm);
                readParams();
            }
            else if (cc == 11)
            {
                setParamFromCc(kSwell, norm);
                readParams();
            }
            else if (cc == 64)
            {
                const bool down = (ev.controllerValue() >= 64);
                if (sustainDown_ && !down)
                {
                    for (int v = 0; v < kMaxVoices; ++v)
                    {
                        Voice& vc = voices_[(size_t)v];
                        if (vc.sustained && !vc.held)
                        {
                            vc.sustained = false;
                            vc.env.noteOff();
                        }
                    }
                }
                sustainDown_ = down;
            }
            else if (cc == 120)
            {
                // All Sound Off
                sustainDown_ = false;
                monoNumHeld_ = 0;
                for (int v = 0; v < kMaxVoices; ++v)
                {
                    voices_[(size_t)v].held = false;
                    voices_[(size_t)v].sustained = false;
                    voices_[(size_t)v].env.reset();
                }
            }
            else if (cc == 123)
            {
                // All Notes Off
                sustainDown_ = false;
                monoNumHeld_ = 0;
                for (int v = 0; v < kMaxVoices; ++v)
                {
                    voices_[(size_t)v].held = false;
                    voices_[(size_t)v].sustained = false;
                    voices_[(size_t)v].env.noteOff();
                }
            }
        }
    }

    float nextRand()
    {
        shRng_ ^= shRng_ << 13;
        shRng_ ^= shRng_ >> 17;
        shRng_ ^= shRng_ << 5;
        return ((float)(shRng_ & 0xFFFFu) / 32767.5f) - 1.0f;
    }

    // v0.2: restart this voice's one-shot bandpass sweep
    void startOneShot(Voice& vc)
    {
        vc.sweepPhase = 0.0f;
        vc.sweepSH = nextRand();
        vc.bp.reset();
    }

    void noteOn(int note, float vel)
    {
        if (!p_.polyphonic)
        {
            // Mono mode: high-note priority held stack
            bool found = false;
            for (int i = 0; i < monoNumHeld_; ++i)
                if (monoHeld_[i] == note) { found = true; break; }
            if (!found && monoNumHeld_ < kMaxMonoHeld)
                monoHeld_[monoNumHeld_++] = note;

            int top = note;
            for (int i = 0; i < monoNumHeld_; ++i)
                if (monoHeld_[i] > top) top = monoHeld_[i];

            Voice& vc = voices_[0];
            const bool retrigger = !vc.env.isActive() || !vc.held;
            // v0.2 Glide: from silence start at the new pitch; otherwise glide from the current pitch
            if (retrigger && !vc.env.isActive()) { vc.pitch = (float)top; monoPitchValid_ = false; }
            else if (!monoPitchValid_) { vc.pitch = (float)vc.note; }
            monoPitchValid_ = true;
            monoTarget_ = (float)top;
            glideRate_ = -1.0f;   // recompute: constant-time glide over Glide ms regardless of interval
            startOneShot(vc);   // every mono Note-On restarts the one-shot sweep
            vc.note = top;
            vc.held = true;
            vc.sustained = false;
            vc.vel = 0.55f + 0.45f * vel;
            vc.age = ++ageCtr_;
            if (retrigger)
            {
                vc.osc.resetPhase(0.0f);
                vc.env.noteOn();
            }
            return;
        }

        // Polyphonic mode (8 voices): reuse same note, then inactive, then oldest released, then oldest held
        int slot = -1;
        for (int v = 0; v < kMaxVoices; ++v)
            if (voices_[(size_t)v].note == note && voices_[(size_t)v].env.isActive()) { slot = v; break; }
        if (slot < 0)
        {
            for (int v = 0; v < kMaxVoices; ++v)
                if (!voices_[(size_t)v].env.isActive()) { slot = v; break; }
        }
        if (slot < 0)
        {
            // Prefer stealing oldest non-held voice first
            uint32_t oldest = UINT32_MAX;
            for (int v = 0; v < kMaxVoices; ++v)
            {
                const Voice& vc = voices_[(size_t)v];
                if (!vc.held && vc.age < oldest) { oldest = vc.age; slot = v; }
            }
        }
        if (slot < 0)
        {
            // All 8 voices held: steal oldest voice
            uint32_t oldest = UINT32_MAX;
            for (int v = 0; v < kMaxVoices; ++v)
            {
                if (voices_[(size_t)v].age < oldest) { oldest = voices_[(size_t)v].age; slot = v; }
            }
        }

        Voice& vc = voices_[(size_t)slot];
        const bool wasActive = vc.env.isActive();
        vc.note = note;
        vc.held = true;
        vc.sustained = false;
        vc.vel = 0.55f + 0.45f * vel;
        vc.age = ++ageCtr_;
        if (!wasActive)
        {
            vc.osc.resetPhase(0.0f);
            vc.delay.reset();
            vc.fbLp.reset();
            vc.fbHp.reset();
            vc.lastComb = 0.0f;
            vc.lfoPhase = std::fmod((float)slot * 0.125f * p_.voiceSpread, 1.0f);
        }
        vc.pitch = (float)note;   // no glide in poly
        startOneShot(vc);
        vc.env.noteOn();
    }

    void noteOff(int note)
    {
        if (!p_.polyphonic)
        {
            for (int i = 0; i < monoNumHeld_; ++i)
            {
                if (monoHeld_[i] == note)
                {
                    for (int j = i + 1; j < monoNumHeld_; ++j) monoHeld_[j - 1] = monoHeld_[j];
                    --monoNumHeld_;
                    break;
                }
            }
            Voice& vc = voices_[0];
            if (monoNumHeld_ > 0)
            {
                int top = monoHeld_[0];
                for (int i = 1; i < monoNumHeld_; ++i)
                    if (monoHeld_[i] > top) top = monoHeld_[i];
                vc.note = top;
                vc.held = true;
            }
            else
            {
                vc.held = false;
                if (sustainDown_)
                    vc.sustained = true;
                else
                    vc.env.noteOff();
            }
            return;
        }

        for (int v = 0; v < kMaxVoices; ++v)
        {
            Voice& vc = voices_[(size_t)v];
            if (vc.held && vc.note == note)
            {
                vc.held = false;
                if (sustainDown_)
                    vc.sustained = true;
                else
                    vc.env.noteOff();
            }
        }
    }

    void renderBlock(mpc::ProcessContext& ctx, int from, int to)
    {
        static constexpr float kVoiceRateMult[kMaxVoices] = {
            1.000f, 1.137f, 0.873f, 1.291f, 0.769f, 1.414f, 0.917f, 1.213f
        };
        static constexpr float kVoicePanPos[kMaxVoices] = {
            -0.80f, +0.80f, -0.42f, +0.42f, -1.00f, +1.00f, -0.18f, +0.18f
        };

        float* outL = ctx.outputs[0];
        float* outR = ctx.numOutputs > 1 ? ctx.outputs[1] : nullptr;

        const float centerSamp = kCenterDelayMs * 0.001f * sr_;
        const float msToSamp = 0.001f * sr_;
        const float basePhaseInc = p_.phaseRate / sr_;
        const float sweepIncCtrl = (p_.sweepRate * (float)kCtrl) / sr_;
        const bool needPhaseSlew = (p_.phaseShape >= 2);
        const bool needSweepSlew = (p_.sweepShape >= 2);
        const bool vibOn = p_.vibRate > 0.0f && p_.vibDepth > 0.0f;
        const float vibInc = p_.vibRate / sr_;
        // mono glide: linear in semitones, reaches the new note after Glide ms
        (void)0;
        const float sweepIncSample = p_.sweepRate / sr_;
        const bool oneShot = p_.sweepOneShot;

        // Precompute constant-power pan gains for the 8 voices
        float panL[kMaxVoices], panR[kMaxVoices];
        for (int v = 0; v < kMaxVoices; ++v)
        {
            const float pan = kVoicePanPos[v] * p_.stereoSpread; // -1..+1
            const float ang = (pan + 1.0f) * (0.25f * kPi);      // 0..pi/2
            panL[v] = std::cos(ang);
            panR[v] = std::sin(ang);
        }

        // Harmonics spectral-tilt cutoff: 10% -> ~400 Hz, 80% -> ~7.5 kHz, 100% -> 16 kHz
        const float harmNorm = clamp((p_.harmonics - 0.10f) / 0.90f, 0.0f, 1.0f);
        const float tiltCutoff = 400.0f * std::pow(40.0f, harmNorm); // 400 .. 16000 Hz

        for (int i = from; i < to; ++i)
        {
            // v0.2 vibrato: centred sine pitch LFO (per sample so fast rates stay smooth)
            float vibNow_ = 0.0f;
            if (vibOn)
            {
                vibNow_ = p_.vibDepth * std::sin(kTwoPi * vibPhase_);
                vibPhase_ += vibInc; if (vibPhase_ >= 1.0f) vibPhase_ -= 1.0f;
            }

            if (ctrlCtr_ <= 0)
            {
                ctrlCtr_ = kCtrl;

                // Update voice pitches, tilt filter cutoff, and active voice count
                int active = 0;
                for (int v = 0; v < kMaxVoices; ++v)
                {
                    Voice& vc = voices_[(size_t)v];
                    if (!vc.env.isActive()) continue;
                    ++active;
                    // v0.2: mono glide (semitone-linear), stacked with bend and vibrato
                    if (!p_.polyphonic && v == 0)
                    {
                        const float target = (float)vc.note;
                        if (target != monoTarget_ || glideRate_ < 0.0f)
                        {
                            monoTarget_ = target;
                            glideRate_ = p_.glideMs > 0.5f ? std::fabs(target - vc.pitch) * 1000.0f / (p_.glideMs * sr_) : 1.0e9f;
                        }
                        const float maxStep = glideRate_ * (float)kCtrl;
                        if (vc.pitch < target) vc.pitch = std::min(target, vc.pitch + maxStep);
                        else if (vc.pitch > target) vc.pitch = std::max(target, vc.pitch - maxStep);
                    }
                    else
                        vc.pitch = (float)vc.note;
                    const float basePitch = vc.pitch + bend_ * p_.bendRange;
                    const float hz = midiToHz(basePitch + vibNow_);
                    vc.osc.setFrequency(hz);

                    // v0.2 One-Shot: per-voice sweep phase, advances at Sweep Rate, clamps at 1
                    if (oneShot)
                    {
                        const float lfo = evalSweepOneShot(p_.sweepShape, vc.sweepPhase, vc.sweepSH);
                        const float fcv = p_.centerFreq * std::pow(2.0f, lfo * p_.sweepDepth * 2.5f);
                        vc.bp.set(fcv, p_.widthQ);
                        vc.sweepPhase += sweepIncSample * (float)kCtrl;
                        if (vc.sweepPhase > 1.0f) vc.sweepPhase = 1.0f;
                    }
                    // Key-track floor gently so high notes never vanish at low Harmonics
                    const float vcCut = clamp(std::max(tiltCutoff, hz * 2.2f), 200.0f, 0.45f * sr_);
                    vc.tiltLp.setCutoff(vcCut, sr_);
                }
                polyGainSm_.setTarget(active > 1 ? 1.0f / std::sqrt((float)active) : 1.0f);

                // Advance Bandpass Sweep LFO at control rate
                sweepPhase_ += sweepIncCtrl;
                if (sweepPhase_ >= 1.0f)
                {
                    sweepPhase_ -= std::floor(sweepPhase_);
                    // Deterministic xorshift32 PRNG for Stepped S&H
                    shRng_ ^= shRng_ << 13;
                    shRng_ ^= shRng_ >> 17;
                    shRng_ ^= shRng_ << 5;
                    shValue_ = ((float)(shRng_ & 0xFFFFu) / 32767.5f) - 1.0f;
                }
                const float rawSweep = evalLfo6(p_.sweepShape, sweepPhase_, shValue_);
                if (needSweepSlew)
                    sweepSmooth_ += sweepSlewCoef_ * (rawSweep - sweepSmooth_);
                else
                    sweepSmooth_ = rawSweep;

                // Sweep +/- 2.5 octaves at 100% depth around Center Freq
                const float fc = p_.centerFreq * std::pow(2.0f, sweepSmooth_ * p_.sweepDepth * 2.5f);
                bpL_.set(fc, p_.widthQ);
                bpR_.set(fc, p_.widthQ);
            }
            --ctrlCtr_;

            const float depthMs = depthSm_.process();
            const float depthSamp = depthMs * msToSamp;
            const float pGain = polyGainSm_.process();
            const float fMix = mixSm_.process();
            const float swell = swellSm_.process();
            const float outG = outSm_.process();

            float sumL = 0.0f, sumR = 0.0f;

            for (int v = 0; v < kMaxVoices; ++v)
            {
                Voice& vc = voices_[(size_t)v];
                if (!vc.env.isActive()) continue;

                if (vibOn && ctrlCtr_ != kCtrl - 1)
                    vc.osc.setFrequency(midiToHz(vc.pitch + bend_ * p_.bendRange + vibNow_));

                const float envVal = vc.env.process();
                const float oscOut = vc.osc.process(p_.waveBlend, p_.carrierSuppress);
                const float toned = vc.tiltLp.process(oscOut) * envVal * vc.vel;

                // Per-voice Phase LFO with Voice Spread
                const float rateMult = 1.0f + (kVoiceRateMult[v] - 1.0f) * p_.voiceSpread;
                vc.lfoPhase += basePhaseInc * rateMult;
                if (vc.lfoPhase >= 1.0f) vc.lfoPhase -= std::floor(vc.lfoPhase);

                const float rawLfo = evalLfo4(p_.phaseShape, vc.lfoPhase);
                if (needPhaseSlew)
                    vc.lfoSmooth += phaseSlewCoef_ * (rawLfo - vc.lfoSmooth);
                else
                    vc.lfoSmooth = rawLfo;

                // Soft-clipped damped feedback into the voice's delay line
                float fbSig = vc.fbHp.process(vc.fbLp.process(vc.lastComb)) * p_.feedback;
                fbSig = fastTanh(fbSig);
                vc.delay.write(toned + fbSig);

                // Push-pull through-zero variable delays (cross zero relative delay twice per cycle)
                const float mod = depthSamp * vc.lfoSmooth;
                const float tapA = vc.delay.readCubic(centerSamp + mod);
                const float tapB = vc.delay.readCubic(centerSamp - mod);

                float comb;
                if (p_.polarityInvert)
                    comb = 0.65f * (tapA - 0.88f * tapB);
                else
                    comb = 0.55f * (tapA + tapB);

                vc.lastComb = comb;
                if (oneShot)
                {
                    const float wet = vc.bp.process(comb);
                    comb = (1.0f - fMix) * comb + fMix * wet;
                }

                sumL += comb * panL[v];
                sumR += comb * panR[v];
            }

            sumL *= pGain;
            sumR *= pGain;

            // Sweeping stereo TPT Bandpass formant filter
            const float wetL = bpL_.process(sumL);
            const float wetR = bpR_.process(sumR);

            float yL = oneShot ? sumL : (1.0f - fMix) * sumL + fMix * wetL;
            float yR = oneShot ? sumR : (1.0f - fMix) * sumR + fMix * wetR;

            const float gain = swell * outG;
            yL = safety(dcL_.process(yL * gain));
            yR = safety(dcR_.process(yR * gain));

            outL[i] = yL;
            if (outR) outR[i] = yR;
        }
    }

    void applyPendingResets()
    {
        for (int b = 0; b < 4; ++b)
            if (resetPending_[(size_t)b].exchange(false, std::memory_order_acq_rel))
                resetPage(kResetCarrier + b);
    }

    void resetToDefault(int idx)
    {
        const mpc::Param& pr = param(idx);
        set(idx, pr.def);
        hostDirty_[(size_t)idx].store(true, std::memory_order_release);
    }

    void resetPage(int button)
    {
        static const int carrier[]  = { kWaveBlend, kCarrierSuppress, kHarmonics, kStereoSpread, kAttack, kRelease, kOutput, kVibRate, kVibDepth };
        static const int phase[]    = { kDelayDepth, kPhaseRate, kPhaseShape, kVoiceSpread, kPolarity, kFeedback };
        static const int bandpass[] = { kCenterFreq, kWidthQ, kSweepDepth, kSweepRate, kSweepShape, kFilterMix, kSweepMode };
        static const int midi[]     = { kPolyphonic, kCc1Wheel, kCc74, kCc76, kSwell, kBendRange, kGlide };

        const int* list = carrier;
        int n = (int)(sizeof(carrier) / sizeof(carrier[0]));
        if (button == kResetPhase)    { list = phase;    n = (int)(sizeof(phase) / sizeof(phase[0])); }
        if (button == kResetBandpass) { list = bandpass; n = (int)(sizeof(bandpass) / sizeof(bandpass[0])); }
        if (button == kResetMidi)     { list = midi;     n = (int)(sizeof(midi) / sizeof(midi[0])); }

        for (int i = 0; i < n; ++i) resetToDefault(list[i]);

        // Snap the momentary Reset button itself back to Off
        setNormalised(button, 0.0f);
        hostDirty_[(size_t)button].store(true, std::memory_order_release);
    }

    void notifierLoop()
    {
        while (!quit_.load(std::memory_order_relaxed))
        {
            for (int i = 0; i < numParams() && i < kMaxTracked; ++i)
                if (hostDirty_[(size_t)i].exchange(false, std::memory_order_acq_rel))
                    notifyHostParameterChanged(i);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }

    static inline float safety(float y)
    {
        const float a = std::fabs(y);
        if (a <= 0.8f) return y;
        const float l = 0.8f + 0.2f * fastTanh((a - 0.8f) * 5.0f);
        return y < 0.0f ? -l : l;
    }

    float sr_ = 44100.0f;
    Voice voices_[kMaxVoices];
    TptBandpass bpL_, bpR_;
    DCBlocker dcL_, dcR_;
    Smoother polyGainSm_, swellSm_, outSm_, depthSm_, mixSm_;

    int monoHeld_[kMaxMonoHeld] = {};
    int monoNumHeld_ = 0;
    bool sustainDown_ = false;
    float bend_ = 0.0f;
    uint32_t ageCtr_ = 0;
    int ctrlCtr_ = 0;
    float vibPhase_ = 0.0f;
    bool monoPitchValid_ = false;
    float monoTarget_ = -1.0f;
    float glideRate_ = -1.0f;

    float sweepPhase_ = 0.0f;
    float sweepSmooth_ = 0.0f;
    float phaseSlewCoef_ = 0.01f;
    float sweepSlewCoef_ = 0.05f;
    uint32_t shRng_ = 0x51A7C0DEu;
    float shValue_ = 0.0f;

    std::atomic<bool> resetPending_[4] = {};
    std::atomic<bool> hostDirty_[kMaxTracked] = {};
    std::atomic<bool> quit_{false};
    std::thread notifier_;
    bool snappingDepth_ = false;
    bool snappingVib_ = false;
};

MPC_PLUGIN_ENTRY(ShowWave)
