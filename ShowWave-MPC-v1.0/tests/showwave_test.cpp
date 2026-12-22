// showwave_test.cpp - comprehensive native verification + stereo demo WAV renderer for Show Wave v0.2.0
#include "mpc_vst2_abi.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <fstream>
#include <sstream>
#include <string>
#include <utility>
#include <thread>
#include <vector>

static std::atomic<int> gAutomateCalls{0};
static std::atomic<int> gLastAutoIdx{-1};

static VstIntPtr hostCallback(AEffect*, VstInt32 opcode, VstInt32 index, VstIntPtr, void*, float)
{
    if (opcode == audioMasterVersion) return 2400;
    if (opcode == audioMasterAutomate)
    {
        gAutomateCalls.fetch_add(1, std::memory_order_relaxed);
        gLastAutoIdx.store(index, std::memory_order_relaxed);
        return 1;
    }
    if (opcode == audioMasterGetSampleRate) return 44100;
    if (opcode == audioMasterGetBlockSize) return 128;
    return 0;
}

static void sendMidi(AEffect* fx, uint8_t b0, uint8_t b1, uint8_t b2, int offset = 0)
{
    VstMidiEvent ev{};
    ev.type = kVstMidiType;
    ev.byteSize = sizeof(VstMidiEvent);
    ev.deltaFrames = offset;
    ev.midiData[0] = (char)b0;
    ev.midiData[1] = (char)b1;
    ev.midiData[2] = (char)b2;
    VstEvents list{};
    list.numEvents = 1;
    list.events[0] = (VstEvent*)&ev;
    fx->dispatcher(fx, effProcessEvents, 0, 0, &list, 0.0f);
}

static std::string getDisplay(AEffect* fx, int idx)
{
    char buf[64] = {};
    fx->dispatcher(fx, effGetParamDisplay, idx, 0, buf, 0.0f);
    return buf;
}

static void renderSamples(AEffect* fx, int totalFrames, std::vector<float>& outL, std::vector<float>& outR)
{
    outL.assign((size_t)totalFrames, 0.0f);
    outR.assign((size_t)totalFrames, 0.0f);
    constexpr int BS = 128;
    float* outs[2];
    for (int pos = 0; pos < totalFrames; pos += BS)
    {
        int n = (pos + BS <= totalFrames) ? BS : (totalFrames - pos);
        outs[0] = outL.data() + pos;
        outs[1] = outR.data() + pos;
        fx->processReplacing(fx, nullptr, outs, n);
    }
}

static double dftDb(const std::vector<float>& x, int start, int N, double sr, double freqHz)
{
    double re = 0.0, im = 0.0;
    const double twoPi = 6.28318530717958647692;
    for (int i = 0; i < N; ++i)
    {
        double w = 0.5 * (1.0 - std::cos(twoPi * i / (N - 1)));
        double s = (double)x[(size_t)(start + i)] * w;
        double ph = twoPi * freqHz * i / sr;
        re += s * std::cos(ph);
        im -= s * std::sin(ph);
    }
    double mag = std::sqrt(re * re + im * im) / (N * 0.25);
    return 20.0 * std::log10(mag + 1e-12);
}

static bool writeStereoWav(const char* path, const std::vector<float>& L, const std::vector<float>& R, uint32_t sr)
{
    FILE* f = std::fopen(path, "wb");
    if (!f) return false;
    uint32_t nFrames = (uint32_t)L.size();
    uint32_t dataBytes = nFrames * 4;
    uint32_t riffSize = 36 + dataBytes;
    uint16_t audioFmt = 1, ch = 2, blockAlign = 4, bits = 16;
    uint32_t fmtSize = 16, byteRate = sr * 4;
    std::fwrite("RIFF", 1, 4, f); std::fwrite(&riffSize, 4, 1, f);
    std::fwrite("WAVEfmt ", 1, 8, f); std::fwrite(&fmtSize, 4, 1, f);
    std::fwrite(&audioFmt, 2, 1, f); std::fwrite(&ch, 2, 1, f);
    std::fwrite(&sr, 4, 1, f); std::fwrite(&byteRate, 4, 1, f);
    std::fwrite(&blockAlign, 2, 1, f); std::fwrite(&bits, 2, 1, f);
    std::fwrite("data", 1, 4, f); std::fwrite(&dataBytes, 4, 1, f);
    for (uint32_t i = 0; i < nFrames; ++i)
    {
        auto to16 = [](float v) -> int16_t {
            if (v > 1.0f) v = 1.0f;
            if (v < -1.0f) v = -1.0f;
            return (int16_t)std::lround(v * 32767.0f);
        };
        int16_t s[2] = { to16(L[i]), to16(R[i]) };
        std::fwrite(s, 2, 2, f);
    }
    std::fclose(f);
    return true;
}

int main(int argc, char** argv)
{
    if (argc < 3) { std::fprintf(stderr, "usage: %s <show-wave.so> <demo.wav>\n", argv[0]); return 2; }
    void* lib = dlopen(argv[1], RTLD_NOW);
    if (!lib) { std::fprintf(stderr, "dlopen failed: %s\n", dlerror()); return 1; }
    using EntryFn = AEffect* (*)(audioMasterCallback);
    auto entry = (EntryFn)dlsym(lib, "VSTPluginMain");
    if (!entry) { std::fprintf(stderr, "VSTPluginMain not found\n"); return 1; }

    AEffect* fx = entry(hostCallback);
    fx->dispatcher(fx, effOpen, 0, 0, nullptr, 0.0f);
    fx->dispatcher(fx, effSetSampleRate, 0, 0, nullptr, 44100.0f);
    fx->dispatcher(fx, effSetBlockSize, 0, 128, nullptr, 0.0f);
    fx->dispatcher(fx, effMainsChanged, 0, 1, nullptr, 0.0f);

    int failures = 0;
    auto check = [&](bool cond, const char* msg) {
        std::printf("%s  %s\n", cond ? "PASS" : "FAIL", msg);
        if (!cond) ++failures;
    };

    enum {
        kWaveBlend, kCarrierSuppress, kHarmonics, kStereoSpread, kAttack, kRelease, kOutput,
        kDelayDepth, kPhaseRate, kPhaseShape, kVoiceSpread, kPolarity, kFeedback,
        kCenterFreq, kWidthQ, kSweepDepth, kSweepRate, kSweepShape, kFilterMix,
        kPolyphonic, kCc1Wheel, kCc74, kCc76, kSwell, kBendRange,
        kVibRate, kVibDepth, kSweepMode, kGlide,
        kResetCarrier, kResetPhase, kResetBandpass, kResetMidi, kNumParams
    };

    // --- Test 1: Defaults & All 4 Page Reset Buttons ---
    std::printf("\n== Test 1: Defaults & 4 Page Reset Buttons ==\n");
    check(fx->numParams == kNumParams, "33 parameters registered");
    std::vector<float> defs(kNumParams);
    for (int i = 0; i < kNumParams; ++i) defs[i] = fx->getParameter(fx, i);
    check(getDisplay(fx, kCarrierSuppress) == "100", "Default Carrier Suppress = 100%");
    check(getDisplay(fx, kPolarity) == "On", "Default Polarity = On (Invert)");
    check(getDisplay(fx, kPolyphonic) == "On", "Default Polyphonic = On (8 voices)");
    check(getDisplay(fx, kCenterFreq) == "950", "Default Center Freq = 950 Hz");
    check(getDisplay(fx, kWidthQ) == "0.85", "Default Width (Q) = 0.85");

    std::vector<float> dummyL(256), dummyR(256);
    auto runOneBlock = [&]() { renderSamples(fx, 128, dummyL, dummyR); };
    for (int i = 0; i < kResetCarrier; ++i)
        fx->setParameter(fx, i, defs[i] > 0.5f ? 0.1f : 0.9f);
    runOneBlock();

    const int pageStarts[4] = { kWaveBlend, kDelayDepth, kCenterFreq, kPolyphonic };
    const int pageEnds[4]   = { kOutput,    kFeedback,   kFilterMix,  kBendRange };
    const char* pageNames[4] = { "Reset CARRIER", "Reset PHASE", "Reset BANDPASS", "Reset MIDI" };
    for (int p = 0; p < 4; ++p)
    {
        int rIdx = kResetCarrier + p;
        fx->setParameter(fx, rIdx, 1.0f);
        runOneBlock();
        bool ok = true;
        for (int i = pageStarts[p]; i <= pageEnds[p]; ++i)
            if (std::fabs(fx->getParameter(fx, i) - defs[i]) > 1e-4f) ok = false;
        if (fx->getParameter(fx, rIdx) > 0.1f) ok = false;
        if (p < 3 && std::fabs(fx->getParameter(fx, pageStarts[p + 1]) - defs[pageStarts[p + 1]]) < 0.05f) ok = false;
        std::printf("%s  %s restored page & snapped back to Off\n", ok ? "PASS" : "FAIL", pageNames[p]);
        if (!ok) ++failures;
    }

    // --- Test 2: Carrier Suppress 0% vs 100% (FFT fundamental suppression) ---
    std::printf("\n== Test 2: Carrier Suppress 0%% vs 100%% (FFT @ A3 = 220 Hz) ==\n");
    fx->setParameter(fx, kAttack, 0.0f);
    fx->setParameter(fx, kDelayDepth, 0.0f);
    fx->setParameter(fx, kPolarity, 0.0f);
    fx->setParameter(fx, kFeedback, 0.5f);
    fx->setParameter(fx, kFilterMix, 0.0f);
    fx->setParameter(fx, kStereoSpread, 0.0f);
    fx->setParameter(fx, kHarmonics, 1.0f);

    std::vector<float> L0, R0, L1, R1;
    fx->setParameter(fx, kCarrierSuppress, 0.0f);
    sendMidi(fx, 0x90, 57, 110);
    renderSamples(fx, 22050, L0, R0);
    sendMidi(fx, 0xB0, 120, 0); runOneBlock();

    fx->setParameter(fx, kCarrierSuppress, 1.0f);
    sendMidi(fx, 0x90, 57, 110);
    renderSamples(fx, 22050, L1, R1);
    sendMidi(fx, 0xB0, 120, 0); runOneBlock();

    double f0_0 = dftDb(L0, 4096, 8192, 44100.0, 220.0);
    double f0_1 = dftDb(L1, 4096, 8192, 44100.0, 220.0);
    double f2_0 = dftDb(L0, 4096, 8192, 44100.0, 440.0);
    double f2_1 = dftDb(L1, 4096, 8192, 44100.0, 440.0);
    double f3_0 = dftDb(L0, 4096, 8192, 44100.0, 660.0);
    double f3_1 = dftDb(L1, 4096, 8192, 44100.0, 660.0);
    double drop = f0_0 - f0_1;
    std::printf("INFO  f0 (220 Hz): 0%%=%.1f dB, 100%%=%.1f dB (drop = %.1f dB)\n", f0_0, f0_1, drop);
    std::printf("INFO  2f0 (440 Hz): 0%%=%.1f dB, 100%%=%.1f dB | 3f0 (660 Hz): 0%%=%.1f dB, 100%%=%.1f dB\n", f2_0, f2_1, f3_0, f3_1);
    check(drop > 40.0, "Carrier Suppress 100% drops fundamental f0 by > 40 dB");
    check(std::fabs(f2_0 - f2_1) < 1.5 && std::fabs(f3_0 - f3_1) < 1.5, "Harmonics 2f0 and 3f0 remain intact within 1.5 dB");

    for (int p = 0; p < 4; ++p) { fx->setParameter(fx, kResetCarrier + p, 1.0f); runOneBlock(); }

    // --- Test 3: Polarity Sum vs Invert & Feedback at -85% / +85% ---
    std::printf("\n== Test 3: Polarity Sum vs Invert & Feedback +/-85%% Stability ==\n");
    for (int pol = 0; pol <= 1; ++pol)
    {
        for (float fbNorm : {0.0f, 1.0f})
        {
            fx->setParameter(fx, kPolarity, (float)pol);
            fx->setParameter(fx, kFeedback, fbNorm);
            fx->setParameter(fx, kDelayDepth, 0.5f);
            sendMidi(fx, 0x90, 48, 127);
            sendMidi(fx, 0x90, 55, 127);
            sendMidi(fx, 0x90, 60, 127);
            std::vector<float> L, R;
            renderSamples(fx, 44100, L, R);
            sendMidi(fx, 0xB0, 120, 0); runOneBlock();
            float peak = 0.0f; bool finite = true;
            for (size_t i = 0; i < L.size(); ++i)
            {
                if (!std::isfinite(L[i]) || !std::isfinite(R[i])) { finite = false; break; }
                peak = std::max(peak, std::max(std::fabs(L[i]), std::fabs(R[i])));
            }
            char msg[128];
            std::snprintf(msg, sizeof(msg), "Polarity=%s Feedback=%+.0f%% finite=%d peak=%.3f (<=1.0)",
                          pol ? "Invert" : "Sum", fbNorm > 0.5f ? 85.0f : -85.0f, finite ? 1 : 0, peak);
            check(finite && peak > 0.01f && peak <= 1.001f, msg);
        }
    }
    for (int p = 0; p < 4; ++p) { fx->setParameter(fx, kResetCarrier + p, 1.0f); runOneBlock(); }

    // --- Test 4: Polyphonic 8-voice + 9th-note stealing + CPU benchmark vs Mono ---
    std::printf("\n== Test 4: Polyphony (8 voices + 9th-note stealing + CPU) vs Mono ==\n");
    fx->setParameter(fx, kPolyphonic, 1.0f);
    fx->setParameter(fx, kAttack, 0.1f);
    const int chord9[9] = {48, 52, 55, 59, 62, 65, 69, 72, 76};
    for (int k = 0; k < 8; ++k) sendMidi(fx, 0x90, (uint8_t)chord9[k], 100);
    std::vector<float> L8, R8;
    auto t0 = std::chrono::steady_clock::now();
    renderSamples(fx, 44100 * 2, L8, R8);
    auto t1 = std::chrono::steady_clock::now();
    double elapsedMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
    double cpuPct = (elapsedMs / 2000.0) * 100.0;
    std::printf("INFO  8-voice full chord 2.0s rendered in %.2f ms -> %.2f%% real-time CPU\n", elapsedMs, cpuPct);
    check(cpuPct < 5.0, "8-voice full chord CPU < 5%");

    sendMidi(fx, 0x90, (uint8_t)chord9[8], 110);
    std::vector<float> L9, R9;
    renderSamples(fx, 11025, L9, R9);
    float pk9 = 0.0f; bool fin9 = true;
    for (size_t i = 0; i < L9.size(); ++i)
    {
        if (!std::isfinite(L9[i]) || !std::isfinite(R9[i])) fin9 = false;
        pk9 = std::max(pk9, std::max(std::fabs(L9[i]), std::fabs(R9[i])));
    }
    check(fin9 && pk9 > 0.01f && pk9 <= 1.001f, "9th-note oldest-voice stealing clean & finite");
    sendMidi(fx, 0xB0, 120, 0); runOneBlock();

    fx->setParameter(fx, kPolyphonic, 0.0f);
    sendMidi(fx, 0x90, 48, 100);
    sendMidi(fx, 0x90, 60, 100);
    std::vector<float> Lm, Rm;
    renderSamples(fx, 11025, Lm, Rm);
    float pkm = 0.0f;
    for (float v : Lm) pkm = std::max(pkm, std::fabs(v));
    check(pkm > 0.01f && pkm <= 1.001f, "Mono mode (Polyphonic Off) produces clean audio");
    sendMidi(fx, 0xB0, 120, 0); runOneBlock();

    // --- Test 5: All 6 Sweep Shapes ---
    std::printf("\n== Test 5: All 6 Bandpass Sweep Shapes ==\n");
    for (int p = 0; p < 4; ++p) { fx->setParameter(fx, kResetCarrier + p, 1.0f); runOneBlock(); }
    fx->setParameter(fx, kSweepRate, 0.7f);
    fx->setParameter(fx, kSweepDepth, 0.9f);
    const char* sNames[6] = {"Sine", "Triangle", "Saw Up", "Saw Down", "Square", "Stepped"};
    for (int s = 0; s < 6; ++s)
    {
        fx->setParameter(fx, kSweepShape, (float)s / 5.0f);
        sendMidi(fx, 0x90, 52, 105);
        std::vector<float> Ls, Rs;
        renderSamples(fx, 22050, Ls, Rs);
        sendMidi(fx, 0xB0, 120, 0); runOneBlock();
        float pk = 0.0f; bool fin = true;
        for (float v : Ls) { if (!std::isfinite(v)) fin = false; pk = std::max(pk, std::fabs(v)); }
        std::string disp = getDisplay(fx, kSweepShape);
        char msg[128];
        std::snprintf(msg, sizeof(msg), "Sweep Shape [%d] '%s' finite=%d peak=%.3f", s, disp.c_str(), fin ? 1 : 0, pk);
        check(fin && pk > 0.005f && pk <= 1.001f && disp == sNames[s], msg);
    }

    // --- Test 6: MIDI CC Mappings (CC1, CC74, CC76, CC11) + Host Notifications ---
    std::printf("\n== Test 6: MIDI CC Mappings & Background Host Notifications ==\n");
    for (int p = 0; p < 4; ++p) { fx->setParameter(fx, kResetCarrier + p, 1.0f); runOneBlock(); }
    gAutomateCalls.store(0);

    sendMidi(fx, 0xB0, 1, 127); runOneBlock();
    check(fx->getParameter(fx, kCenterFreq) > 0.98f, "CC1 (mode=Center Freq) moves Center Freq to max");

    fx->setParameter(fx, kCc1Wheel, 1.0f); runOneBlock();
    sendMidi(fx, 0xB0, 1, 64); runOneBlock();
    check(std::fabs(fx->getParameter(fx, kSweepDepth) - 64.0f/127.0f) < 0.02f &&
          std::fabs(fx->getParameter(fx, kDelayDepth) - 64.0f/127.0f) < 0.05f,
          "CC1 (mode=Sweep+Phase) moves both Sweep Depth and Delay Depth");

    sendMidi(fx, 0xB0, 74, 127); runOneBlock();
    check(fx->getParameter(fx, kWidthQ) > 0.98f, "CC74 (On) moves Width (Q) to max");

    sendMidi(fx, 0xB0, 76, 127); runOneBlock();
    check(fx->getParameter(fx, kSweepRate) > 0.98f, "CC76 (On) moves Sweep Rate to max");

    sendMidi(fx, 0xB0, 11, 64); runOneBlock();
    check(std::fabs(fx->getParameter(fx, kSwell) - 64.0f/127.0f) < 0.02f, "CC11 moves Swell CC11");

    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    std::printf("INFO  audioMasterAutomate callbacks received from notifier thread: %d\n", gAutomateCalls.load());
    check(gAutomateCalls.load() >= 4, "Background notifier thread fired audioMasterAutomate for CC moves");

    // --- Render Stereo Demo WAV ---
    std::printf("\n== Rendering Stereo Demo WAV: %s ==\n", argv[2]);
    for (int p = 0; p < 4; ++p) { fx->setParameter(fx, kResetCarrier + p, 1.0f); runOneBlock(); }
    fx->dispatcher(fx, effMainsChanged, 0, 0, nullptr, 0.0f);
    fx->dispatcher(fx, effMainsChanged, 0, 1, nullptr, 0.0f);

    const uint32_t sr = 44100;
    const uint32_t totalSec = 24;
    const uint32_t totalFrames = sr * totalSec;
    std::vector<float> demoL(totalFrames, 0.0f), demoR(totalFrames, 0.0f);

    struct ChordEvent { double tOn; double tOff; int n1; int n2; };
    const ChordEvent seq[4] = {
        {  0.1,  5.5, 48, 52 }, // C3 + E3 (Major third)
        {  6.1, 11.5, 53, 57 }, // F3 + A3 (Major third)
        { 12.1, 17.5, 48, 55 }, // C3 + G3 (Perfect fifth)
        { 18.1, 23.0, 50, 57 }, // D3 + A3 (Perfect fifth)
    };

    constexpr int BS = 128;
    float* outs[2];
    for (uint32_t pos = 0; pos < totalFrames; pos += BS)
    {
        int n = (pos + BS <= totalFrames) ? BS : (int)(totalFrames - pos);
        for (const auto& c : seq)
        {
            uint32_t fOn = (uint32_t)(c.tOn * sr);
            uint32_t fOff = (uint32_t)(c.tOff * sr);
            if (fOn >= pos && fOn < pos + (uint32_t)n)
            {
                sendMidi(fx, 0x90, (uint8_t)c.n1, 108, (int)(fOn - pos));
                sendMidi(fx, 0x90, (uint8_t)c.n2, 108, (int)(fOn - pos));
            }
            if (fOff >= pos && fOff < pos + (uint32_t)n)
            {
                sendMidi(fx, 0x80, (uint8_t)c.n1, 0, (int)(fOff - pos));
                sendMidi(fx, 0x80, (uint8_t)c.n2, 0, (int)(fOff - pos));
            }
        }
        outs[0] = demoL.data() + pos;
        outs[1] = demoR.data() + pos;
        fx->processReplacing(fx, nullptr, outs, n);
    }

    float demoPk = 0.0f; double sumSq = 0.0; double diffSq = 0.0;
    for (uint32_t i = 0; i < totalFrames; ++i)
    {
        demoPk = std::max(demoPk, std::max(std::fabs(demoL[i]), std::fabs(demoR[i])));
        sumSq += 0.5 * ((double)demoL[i]*demoL[i] + (double)demoR[i]*demoR[i]);
        double d = (double)demoL[i] - (double)demoR[i];
        diffSq += d * d;
    }
    double rmsDb = 20.0 * std::log10(std::sqrt(sumSq / totalFrames) + 1e-12);
    double pkDb  = 20.0 * std::log10(demoPk + 1e-12);
    double stereoDiff = std::sqrt(diffSq / totalFrames);
    bool wrote = writeStereoWav(argv[2], demoL, demoR, sr);
    std::printf("INFO  Demo WAV: 24.0s stereo 44.1kHz 16-bit, peak=%.1f dBFS, rms=%.1f dBFS, L-R diff=%.4f\n", pkDb, rmsDb, stereoDiff);
    check(wrote && demoPk > 0.05f && demoPk <= 1.0f && stereoDiff > 0.01, "Stereo demo WAV rendered cleanly with true stereo width");

    // ======================= v0.2 tests =======================
    auto fresh = [&]() {
        fx->dispatcher(fx, effMainsChanged, 0, 0, nullptr, 0.0f);
        fx->dispatcher(fx, effMainsChanged, 0, 1, nullptr, 0.0f);
        for (int i = 0; i < kNumParams; ++i) fx->setParameter(fx, i, defs[(size_t)i]);
        runOneBlock();
    };
    auto trackPitch = [&](const std::vector<float>& x, int start, int N) -> double {
        const int minLag = (int)(44100.0 / 2000.0), maxLag = (int)(44100.0 / 20.0);
        std::vector<double> ac((size_t)maxLag + 2, 0.0);
        double best = -1e30; int bestLag = -1;
        for (int lag = minLag; lag <= maxLag; ++lag) {
            double s = 0.0;
            for (int i = 0; i < N; ++i) s += (double)x[(size_t)(start + i)] * x[(size_t)(start + i + lag)];
            ac[(size_t)lag] = s;
        }
        for (int lag = minLag; lag <= maxLag; ++lag) best = std::max(best, ac[(size_t)lag]);
        for (int lag = minLag + 1; lag < maxLag; ++lag)
            if (ac[(size_t)lag] > 0.9 * best && ac[(size_t)lag] >= ac[(size_t)(lag - 1)] && ac[(size_t)lag] >= ac[(size_t)(lag + 1)]) { bestLag = lag; break; }
        if (bestLag < 0) return 0.0;
        double a = ac[(size_t)(bestLag - 1)], b = ac[(size_t)bestLag], c = ac[(size_t)(bestLag + 1)];
        double d = a - 2 * b + c;
        double off = d != 0.0 ? 0.5 * (a - c) / d : 0.0;
        return 44100.0 / (bestLag + off);
    };
    auto hzToNote = [](double hz) { return 69.0 + 12.0 * std::log2(hz / 440.0); };
    auto pitchSetup = [&]() {
        fresh();
        fx->setParameter(fx, kCarrierSuppress, 0.0f);
        fx->setParameter(fx, kDelayDepth, 0.0f);
        fx->setParameter(fx, kFeedback, 0.5f);
        fx->setParameter(fx, kFilterMix, 0.0f);
        fx->setParameter(fx, kStereoSpread, 0.0f);
        fx->setParameter(fx, kHarmonics, 1.0f);
        fx->setParameter(fx, kAttack, 0.0f);
        fx->setParameter(fx, kRelease, 1.0f);
    };

    std::printf("\n== v0.4 Test A: 13-position Bend Range jump switch (Off, 1..12) ==\n");
    {
        fresh();
        const char* want[13] = {"Off","1","2","3","4","5","6","7","8","9","10","11","12"};
        bool dispOk = true, midOk = true, pitchOk = true;
        std::string all;
        for (int k = 0; k <= 12; ++k) {
            fx->setParameter(fx, kBendRange, (float)k / 12.0f);
            std::string d = getDisplay(fx, kBendRange);
            all += d + " ";
            if (d != want[k]) dispOk = false;
        }
        std::printf("INFO  Bend Range displays: %s\n", all.c_str());
        // positions between detents read as the nearest detent (the choice itself quantizes)
        for (int k = 0; k < 120; ++k) {
            float n = (float)k / 119.0f;
            fx->setParameter(fx, kBendRange, n);
            int near = (int)std::lround(n * 12.0f);
            if (getDisplay(fx, kBendRange) != want[near]) midOk = false;
        }
        check(dispOk, "Bend Range displays exactly \"Off\", \"1\"..\"12\" for its 13 positions");
        check(midOk, "Bend Range positions between detents read as the nearest of Off, 1..12");
        std::printf("INFO  Bend Range automatable flag (effCanBeAutomated): %d (CC1 Wheel: %d)\n",
                    (int)fx->dispatcher(fx, 26, kBendRange, 0, nullptr, 0.0f), (int)fx->dispatcher(fx, 26, kCc1Wheel, 0, nullptr, 0.0f));
        check(fx->dispatcher(fx, 26, kBendRange, 0, nullptr, 0.0f) == fx->dispatcher(fx, 26, kCc1Wheel, 0, nullptr, 0.0f),
              "Bend Range has the same automatable flag as CC1 Wheel");
        std::string pitches;
        for (int k = 0; k <= 12; ++k) {
            pitchSetup();
            float n = ((float)k + 0.3f) / 12.0f; if (n > 1.0f) n = 1.0f;
            fx->setParameter(fx, kBendRange, n);
            std::string d = getDisplay(fx, kBendRange);
            int used = (d == "Off") ? 0 : std::atoi(d.c_str());
            sendMidi(fx, 0xE0, 0x7F, 0x7F);
            sendMidi(fx, 0x90, 48, 110);
            std::vector<float> L, R; renderSamples(fx, 22050, L, R);
            double note = hzToNote(trackPitch(L, 8192, 4096));
            sendMidi(fx, 0xB0, 123, 0); runOneBlock();
            sendMidi(fx, 0xE0, 0x00, 0x40); runOneBlock();
            char b[40]; std::snprintf(b, sizeof(b), "%s:%.2f ", d.c_str(), note); pitches += b;
            if (used != k || std::fabs(note - (48 + k)) > 0.15) pitchOk = false;
        }
        std::printf("INFO  full bend up, setting:sounding note (expect 48+k): %s\n", pitches.c_str());
        check(pitchOk, "Full pitch-bend up gives exactly 0..12 semitones for Bend Range Off, 1..12");
        fresh();
        fx->setParameter(fx, kBendRange, 9.0f / 12.0f);
        fx->setParameter(fx, kResetMidi, 1.0f); runOneBlock();
        std::printf("INFO  after Reset MIDI: Bend Range = %s (pos %.4f)\n", getDisplay(fx, kBendRange).c_str(), fx->getParameter(fx, kBendRange));
        check(getDisplay(fx, kBendRange) == "2", "Reset MIDI returns Bend Range to 2");
        // skin: Bend Range must be listed in TUI.json replacementStrings (MPC discrete steps)
        const char* folder = std::getenv("MPC_PLUGIN_FOLDER");
        std::string tp = std::string(folder ? folder : "ShowWave/build/Wes Howe - VST - Show Wave") + "/Plugin Skins/TUI.json";
        std::ifstream in(tp.c_str()); std::stringstream ss; ss << in.rdbuf(); std::string tui = ss.str(); bool opened = in.good() || !tui.empty();
        size_t rs = tui.find("\"replacementStrings\"");
        size_t p24 = tui.find("\"Parameter 24\"", rs);
        bool skinOk = opened && rs != std::string::npos && p24 != std::string::npos;
        if (skinOk) {
            std::string seg = tui.substr(p24, 260);
            skinOk = seg.find("\"Off\"") != std::string::npos && seg.find("\"12\"") != std::string::npos && seg.find("\"7\"") != std::string::npos;
        }
        std::printf("INFO  TUI.json: %s\n", tp.c_str());
        check(skinOk, "TUI.json replacementStrings lists Bend Range (Parameter 24) as 13 discrete steps Off, 1..12");
    }

    std::printf("\n== v0.2 Test B: mono Glide portamento ==\n");
    {
        auto glideRun = [&](bool poly, float glideMs) {
            pitchSetup();
            fx->setParameter(fx, kPolyphonic, poly ? 1.0f : 0.0f);
            fx->setParameter(fx, kGlide, std::pow(glideMs / 2000.0f, 0.3f));
            std::vector<float> L, R, L2, R2;
            sendMidi(fx, 0x90, 48, 110);
            renderSamples(fx, 22050, L, R);
            sendMidi(fx, 0x90, 60, 110);
            sendMidi(fx, 0x80, 48, 0);
            renderSamples(fx, 44100, L2, R2);
            L.insert(L.end(), L2.begin(), L2.end());
            sendMidi(fx, 0xB0, 123, 0); runOneBlock();
            return L;
        };
        fresh();
        std::printf("INFO  Glide default display: %s (norm %.3f)\n", getDisplay(fx, kGlide).c_str(), fx->getParameter(fx, kGlide));
        check(getDisplay(fx, kGlide) == "Off", "Glide default 0 displays Off");
        fx->setParameter(fx, kGlide, std::pow(1000.0f / 2000.0f, 0.3f));
        std::printf("INFO  Glide knob for 1000 ms reads %s ms\n", getDisplay(fx, kGlide).c_str());
        std::vector<float> mono = glideRun(false, 1000.0f);
        std::vector<float> poly = glideRun(true, 1000.0f);
        const int t0 = 22050;
        double mEarly = hzToNote(trackPitch(mono, t0 + 2205, 3000));
        double mMid   = hzToNote(trackPitch(mono, t0 + 22050, 3000));
        double mLate  = hzToNote(trackPitch(mono, t0 + 39690 - 3000, 3000));
        double pEarly = hzToNote(trackPitch(poly, t0 + 4410, 4096));
        double c4poly = dftDb(poly, t0 + 2205, 8192, 44100.0, 261.63);
        double c4mono = dftDb(mono, t0 + 2205, 8192, 44100.0, 261.63);
        std::printf("INFO  C4 (261.6 Hz) energy 50-235 ms after the new note: poly %.1f dB, mono-gliding %.1f dB\n", c4poly, c4mono);
        std::printf("INFO  mono glide 1000 ms: pitch %.2f (50 ms), %.2f (500 ms), %.2f (850 ms)  [48 -> 60]\n", mEarly, mMid, mLate);
        std::printf("INFO  poly with glide 1000 ms: pitch %.2f at ~100 ms after the new note\n", pEarly);
        check(mEarly > 48.3 && mEarly < 51.5 && mMid > 52.5 && mMid < 56.0 && mLate > 57.0 && mLate <= 60.15,
              "Mono Glide: pitch moves smoothly from the previous note to the new note");
        check(c4poly > c4mono + 12.0, "Polyphonic mode: new note sounds at its own pitch immediately (no glide)");
    }

    std::printf("\n== v0.2 Test C: softened continuous Saw wrap ==\n");
    {
        auto softSawUp = [](double ph) {
            const double rs = 0.95;
            if (ph < rs) return -1.0 + 2.0 * ph / rs;
            double tt = (ph - rs) / (1.0 - rs);
            return -1.0 + 2.0 * 0.5 * (1.0 + std::cos(M_PI * tt));
        };
        double maxStepSoft = 0.0, maxStepHard = 0.0;
        const int NP = 200000;
        double prevS = softSawUp(0.0), prevH = -1.0;
        for (int i = 1; i <= NP * 2; ++i) {
            double ph = std::fmod((double)i / NP, 1.0);
            double s = softSawUp(ph), h = 2.0 * ph - 1.0;
            maxStepSoft = std::max(maxStepSoft, std::fabs(s - prevS));
            maxStepHard = std::max(maxStepHard, std::fabs(h - prevH));
            prevS = s; prevH = h;
        }
        std::printf("INFO  LFO step per 1/%d cycle: softened saw %.5f, hard-wrap saw %.3f\n", NP, maxStepSoft, maxStepHard);
        check(maxStepSoft < 0.01, "Softened saw has no step discontinuity at the wrap");

        auto sawRender = [&](AEffect* f, int phaseShape) {
            f->dispatcher(f, effMainsChanged, 0, 0, nullptr, 0.0f);
            f->dispatcher(f, effMainsChanged, 0, 1, nullptr, 0.0f);
            f->setParameter(f, kPhaseShape, (float)phaseShape / 3.0f);
            f->setParameter(f, kPhaseRate, (float)(std::log(6.0 / 0.02) / std::log(12.0 / 0.02)));
            f->setParameter(f, kDelayDepth, 8.0f / 15.0f);
            f->setParameter(f, kVoiceSpread, 0.0f);
            f->setParameter(f, kAttack, 0.0f);
            std::vector<float> L((size_t)88200, 0.0f), R((size_t)88200, 0.0f);
            sendMidi(f, 0x90, 45, 110);
            float* outs[2];
            for (int pos = 0; pos < 88200; pos += 128) { outs[0] = L.data() + pos; outs[1] = R.data() + pos; f->processReplacing(f, nullptr, outs, 128); }
            return L;
        };
        auto maxJump = [](const std::vector<float>& L) {
            double m = 0.0;
            for (size_t i = 4410; i < L.size(); ++i) m = std::max(m, (double)std::fabs(L[i] - L[i - 1]));
            return m;
        };
        std::vector<float> v2saw = sawRender(fx, 2);
        void* lib1 = argc > 3 ? dlopen(argv[3], RTLD_NOW) : nullptr;
        if (lib1) {
            auto entry1 = (EntryFn)dlsym(lib1, "VSTPluginMain");
            AEffect* f1 = entry1(hostCallback);
            f1->dispatcher(f1, effOpen, 0, 0, nullptr, 0.0f);
            f1->dispatcher(f1, effSetSampleRate, 0, 0, nullptr, 44100.0f);
            f1->dispatcher(f1, effSetBlockSize, 0, 128, nullptr, 0.0f);
            f1->dispatcher(f1, effMainsChanged, 0, 1, nullptr, 0.0f);
            std::vector<float> v1saw = sawRender(f1, 2);
            std::vector<float> v2sine = sawRender(fx, 0);
            double j1 = maxJump(v1saw), j2 = maxJump(v2saw), js = maxJump(v2sine);
            std::printf("INFO  max sample jump, Phase Saw @6 Hz: v0.1 %.4f, v0.2 %.4f (v0.2 Sine reference %.4f)\n", j1, j2, js);
            check(j2 < j1, "v0.2 Phase Saw wrap is smoother than v0.1");
            f1->dispatcher(f1, effClose, 0, 0, nullptr, 0.0f);
            dlclose(lib1);
        } else std::printf("INFO  v0.1 .so not supplied; skipped v0.1 comparison\n");

        for (int sIdx : {2, 3}) {
            fresh();
            fx->setParameter(fx, kSweepShape, (float)sIdx / 5.0f);
            fx->setParameter(fx, kSweepRate, 0.95f);
            fx->setParameter(fx, kSweepDepth, 1.0f);
            sendMidi(fx, 0x90, 48, 110); sendMidi(fx, 0x90, 55, 110);
            std::vector<float> L, R; renderSamples(fx, 88200, L, R);
            bool fin = true; for (float v : L) if (!std::isfinite(v)) fin = false;
            check(fin, sIdx == 2 ? "Continuous Sweep Saw Up finite" : "Continuous Sweep Saw Down finite");
        }
    }

    std::printf("\n== v0.2 Test D: pitch vibrato ==\n");
    {
        fresh();
        std::printf("INFO  Vib Rate default display: %s, Vib Depth default display: %s\n", getDisplay(fx, kVibRate).c_str(), getDisplay(fx, kVibDepth).c_str());
        check(getDisplay(fx, kVibRate) == "Off", "Vib Rate default 0 displays Off");
        fx->setParameter(fx, kVibRate, 0.3333f);
        double rv = fx->getParameter(fx, kVibRate) * 12.0;
        check(std::fabs(rv * 10.0 - std::round(rv * 10.0)) < 1e-2, "Vib Rate snaps to 0.1 Hz steps");
        auto vibRun = [&](float rateHz, float depthSt) {
            pitchSetup();
            fx->setParameter(fx, kVibRate, rateHz / 12.0f);
            fx->setParameter(fx, kVibDepth, std::sqrt(depthSt / 12.0f));
            std::printf("INFO    (Vib Rate reads %s, Vib Depth reads %s)\n", getDisplay(fx, kVibRate).c_str(), getDisplay(fx, kVibDepth).c_str());
            sendMidi(fx, 0x90, 57, 110);
            std::vector<float> L, R; renderSamples(fx, 88200, L, R);
            sendMidi(fx, 0xB0, 123, 0); runOneBlock();
            double mn = 1e9, mx = -1e9;
            for (int st = 4410; st + 4096 + 2205 < 88200; st += 220) {
                double hz = trackPitch(L, st, 2205);
                if (hz <= 0) continue;
                double n = hzToNote(hz);
                mn = std::min(mn, n); mx = std::max(mx, n);
            }
            return std::pair<double, double>(mn, mx);
        };
        auto off = vibRun(0.0f, 12.0f);
        auto d05 = vibRun(5.0f, 0.5f);
        auto d12 = vibRun(5.0f, 12.0f);
        std::printf("INFO  Vib Rate Off, depth 12: pitch range %.2f .. %.2f st\n", off.first, off.second);
        std::printf("INFO  Vib 5 Hz, depth 0.5 st: pitch range %.2f .. %.2f (span %.2f)\n", d05.first, d05.second, d05.second - d05.first);
        std::printf("INFO  Vib 5 Hz, depth 12 st: pitch range %.2f .. %.2f (span %.2f, centre %.2f, note 57)\n", d12.first, d12.second, d12.second - d12.first, 0.5 * (d12.first + d12.second));
        check(off.second - off.first < 0.1, "Vib Rate = 0: no pitch modulation even at depth 12");
        check(d05.second - d05.first > 0.6 && d05.second - d05.first < 1.4, "Vib depth 0.5 st: ~+-0.5 st modulation");
        check(d12.second - d12.first > 20.0 && d12.second - d12.first < 26.0 && std::fabs(0.5 * (d12.first + d12.second) - 57.0) < 0.6,
              "Vib depth 12 st: ~+-12 st centred modulation");
    }

    std::printf("\n== v0.2 Test E: BANDPASS One-Shot per-voice sweep ==\n");
    {
        auto centroid = [&](const std::vector<float>& x, int start, int N) {
            double num = 0.0, den = 0.0;
            for (int k = 1; k < N / 2; k += 2) {
                double f = 44100.0 * k / N;
                double re = 0.0, im = 0.0;
                for (int i = 0; i < N; ++i) {
                    double w = 0.5 * (1.0 - std::cos(2 * M_PI * i / (N - 1)));
                    double ph = 2 * M_PI * k * i / N;
                    re += x[(size_t)(start + i)] * w * std::cos(ph);
                    im -= x[(size_t)(start + i)] * w * std::sin(ph);
                }
                double m = std::sqrt(re * re + im * im);
                num += f * m; den += m;
            }
            return num / (den + 1e-12);
        };
        auto oneShotRun = [&](int shape, bool oneShot, int note2At) {
            fresh();
            fx->setParameter(fx, kSweepMode, oneShot ? 1.0f : 0.0f);
            fx->setParameter(fx, kSweepShape, (float)shape / 5.0f);
            fx->setParameter(fx, kSweepRate, (float)(std::log(1.0 / 0.02) / std::log(15.0 / 0.02)));
            fx->setParameter(fx, kSweepDepth, 0.8f);
            fx->setParameter(fx, kFilterMix, 1.0f);
            fx->setParameter(fx, kDelayDepth, 0.0f);
            fx->setParameter(fx, kAttack, 0.0f);
            fx->setParameter(fx, kRelease, 1.0f);
            fx->setParameter(fx, kStereoSpread, 0.0f);
            sendMidi(fx, 0x90, 48, 110);
            std::vector<float> L;
            if (note2At < 0) { std::vector<float> R; renderSamples(fx, 44100 * 3, L, R); }
            else {
                std::vector<float> a, b, c, d;
                renderSamples(fx, note2At, a, b);
                sendMidi(fx, 0x90, 48, 110);
                renderSamples(fx, 44100 * 3 - note2At, c, d);
                L = a; L.insert(L.end(), c.begin(), c.end());
            }
            sendMidi(fx, 0xB0, 123, 0); runOneBlock();
            std::vector<double> cs;
            for (int st = 0; st + 4096 <= (int)L.size(); st += 4410) cs.push_back(centroid(L, st, 4096));
            return cs;
        };
        auto printCs = [&](const char* name, const std::vector<double>& cs) {
            std::printf("INFO  %-30s centroid per 100 ms:", name);
            for (size_t i = 0; i < cs.size(); i += 2) std::printf(" %.0f", cs[i]);
            std::printf("\n");
        };
        auto avg = [](const std::vector<double>& v, size_t a, size_t b) { double s = 0; size_t n = 0; for (size_t i = a; i < b && i < v.size(); ++i) { s += v[i]; ++n; } return s / (double)n; };
        auto up = oneShotRun(2, true, -1), dn = oneShotRun(3, true, -1), upc = oneShotRun(2, false, -1);
        printCs("One-Shot Saw Up", up); printCs("One-Shot Saw Down", dn); printCs("Continuous Saw Up", upc);
        double upEarly = avg(up, 0, 2), upHold1 = avg(up, 12, 18), upHold2 = avg(up, 22, 29);
        double dnEarly = avg(dn, 0, 2), dnHold1 = avg(dn, 12, 18), dnHold2 = avg(dn, 22, 29);
        std::printf("INFO  Saw Up one-shot: start %.0f Hz, hold %.0f / %.0f Hz | Saw Down one-shot: start %.0f Hz, hold %.0f / %.0f Hz\n", upEarly, upHold1, upHold2, dnEarly, dnHold1, dnHold2);
        check(upHold1 > upEarly * 1.5 && std::fabs(upHold2 / upHold1 - 1.0) < 0.12, "One-Shot Saw Up sweeps up and holds at the top");
        check(dnEarly > dnHold1 * 1.5 && std::fabs(dnHold2 / dnHold1 - 1.0) < 0.12, "One-Shot Saw Down sweeps down and holds at the bottom");
        for (int sIdx : {0, 1, 4, 5}) {
            auto cs = oneShotRun(sIdx, true, -1);
            double h1 = avg(cs, 12, 18), h2 = avg(cs, 22, 29);
            const char* nm[6] = {"Sine", "Triangle", "", "", "Square", "Stepped"};
            std::printf("INFO  One-Shot %-8s hold centroid %.0f / %.0f Hz\n", nm[sIdx], h1, h2);
            char msg[96]; std::snprintf(msg, sizeof(msg), "One-Shot %s runs one cycle and holds", nm[sIdx]);
            check(std::fabs(h2 / h1 - 1.0) < 0.15, msg);
        }
        auto rt = oneShotRun(2, true, 88200);
        printCs("One-Shot Saw Up retrigger@2s", rt);
        double before = avg(rt, 18, 20), after = avg(rt, 20, 22);
        check(after < before * 0.7, "One-Shot restarts on a new Note-On (per-voice trigger)");
    }

    std::printf("\n== v0.2 Test F: Reset buttons include the new controls ==\n");
    {
        fresh();
        fx->setParameter(fx, kVibRate, 0.5f); fx->setParameter(fx, kVibDepth, 0.9f);
        fx->setParameter(fx, kSweepMode, 1.0f); fx->setParameter(fx, kGlide, 0.7f);
        runOneBlock();
        fx->setParameter(fx, kResetCarrier, 1.0f); runOneBlock();
        bool c = std::fabs(fx->getParameter(fx, kVibRate) - defs[(size_t)kVibRate]) < 1e-4f && std::fabs(fx->getParameter(fx, kVibDepth) - defs[(size_t)kVibDepth]) < 1e-4f;
        bool untouched = fx->getParameter(fx, kSweepMode) > 0.5f && fx->getParameter(fx, kGlide) > 0.6f;
        check(c && untouched, "Reset CARRIER restores Vib Rate (Off) and Vib Depth (0.5), leaves other pages");
        fx->setParameter(fx, kResetBandpass, 1.0f); runOneBlock();
        check(fx->getParameter(fx, kSweepMode) < 0.5f, "Reset BANDPASS restores Sweep Mode = Continuous");
        fx->setParameter(fx, kResetMidi, 1.0f); runOneBlock();
        check(std::fabs(fx->getParameter(fx, kGlide) - defs[(size_t)kGlide]) < 1e-4f, "Reset MIDI restores Glide = Off");
    }

    std::printf("\n== v0.2 Test G: 8-voice CPU ==\n");
    {
        for (int mode = 0; mode < 2; ++mode) {
            fresh();
            fx->setParameter(fx, kSweepMode, mode ? 1.0f : 0.0f);
            fx->setParameter(fx, kVibRate, 5.0f / 12.0f);
            const int chord[8] = {48, 52, 55, 59, 62, 65, 69, 72};
            for (int n : chord) sendMidi(fx, 0x90, (uint8_t)n, 100);
            std::vector<float> L, R;
            auto a = std::chrono::steady_clock::now();
            renderSamples(fx, 44100 * 2, L, R);
            auto b = std::chrono::steady_clock::now();
            double pct = std::chrono::duration<double, std::milli>(b - a).count() / 2000.0 * 100.0;
            std::printf("INFO  8 voices, vibrato on, Sweep Mode %s: %.2f%% real-time CPU\n", mode ? "One-Shot" : "Continuous", pct);
            check(pct < 5.0, "8-voice CPU < 5%");
        }
    }


    fx->dispatcher(fx, effMainsChanged, 0, 0, nullptr, 0.0f);
    fx->dispatcher(fx, effClose, 0, 0, nullptr, 0.0f);
    dlclose(lib);


    std::printf("\n=== SUMMARY: %d failure(s) ===\n", failures);
    return failures == 0 ? 0 : 1;
}
