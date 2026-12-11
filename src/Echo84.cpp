// Echo 84 - an MPC Sample Knob FX by uniqid
//
// An echo effect: one tempo-synced delay line with feedback, damping
// filters on the repeats and a ping-pong mode. All code here is original.
//
// Signal flow (per sample):
//   dry L/R pass through unchanged
//   m   = (L + R) / 2 x Send                  mono into the delay line
//   y   = line[D]                              the tap: the first echo is a
//                                              clean copy of the input
//   fb  = Feedback x loop(y) -> High Damp -> Low Damp
//   line <- m + fb
//   Single: L' = L + y,     R' = R + y
//   Pan:    L' = L + 2 y,   R' = R + 2 line[Dr]  (Dr a little over D / 2)
//   x Level
//
// The loop filter is level-flat (within 0.1 dB) from 25 Hz up, with a
// slight low cut below 20 Hz and a bass phase lag; it is defined in Hz and
// seconds so it works at any sample rate. With High Damp on, the repeats
// are read a little earlier (34 us) so the damped loop keeps its timing.
//
// Parameter 0 is "Level" on purpose: the MPC nudges parameter 0 when it
// prepares the plugin, and a brief level change is harmless (it is also
// held for 50 ms after a reset).

#include "mpc_plugin.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace {

enum ParamIndex
{
    kLevel = 0,  // dB
    kTime,       // note value (choice)
    kFeedback,   // 0..99
    kSend,       // 0..100
    kLowDamp,    // choice: Flat, 80..800 Hz
    kHighDamp,   // choice: 630..12500 Hz, Flat
    kMode,       // choice: Single, Pan
    kNumParams
};

constexpr int    kMaxChannels = 2;
constexpr double kPi          = 3.14159265358979323846;

// ---------------------------------------------------------------------------
// Design values (see README.md, "How it works")
// ---------------------------------------------------------------------------
// Time: note values in quarter notes.
constexpr int kNumTimes = 16;
const char* const kTimeNames[kNumTimes] = {"1/32", "1/16T", "1/32D", "1/16", "1/8T", "1/16D", "1/8", "1/4T",
                                           "1/8D", "1/4",  "1/2T",  "1/4D", "1/2",  "1/1T",  "1/2D", "1/1"};
constexpr double kTimeBeats[kNumTimes] = {1.0 / 8, 1.0 / 6, 3.0 / 16, 1.0 / 4, 1.0 / 3, 3.0 / 8, 1.0 / 2, 2.0 / 3,
                                          3.0 / 4, 1.0,     4.0 / 3,  3.0 / 2, 2.0,     8.0 / 3, 3.0,     4.0};
constexpr int    kDefaultTime = 9;          // 1/4
constexpr double kMinBpm = 30.0, kMaxBpm = 300.0, kFallbackBpm = 120.0;
// The delay counts whole milliseconds (the note length rounded down), less
// 2 samples at 48 kHz. The Pan side's tap: half the delay in ms x 48.188,
// rounded down, less the same 2 samples (48 kHz samples; scaled to the rate).
constexpr double kOffset48 = 2.0, kPanPerMs = 48.188;

// Feedback: loop gain at 0 / 25 / 50 / 75 / 99, linear in between.
constexpr float kFbKnob[5] = {0.0f, 25.0f, 50.0f, 75.0f, 99.0f};
constexpr float kFbGain[5] = {0.0f, 0.25648f, 0.50526f, 0.75338f, 0.99069f};
// Send: level into the delay at 0 / 6 / 25 / 50 / 75 / 100, linear in between.
constexpr float kSendKnob[6] = {0.0f, 6.0f, 25.0f, 50.0f, 75.0f, 100.0f};
constexpr float kSendGain[6] = {0.0f, 0.0627f, 0.25087f, 0.50158f, 0.75285f, 1.0f};

// Damping on the repeats. Low Damp: a DC-blocker high-pass,
// (1 - z^-1) / (1 - q z^-1); High Damp: a one-pole low-pass. The labels are
// the damping frequencies; these are the filters' corners in Hz.
constexpr int kNumLow = 12;     // index 0 = Flat
const char* const kLowNames[kNumLow] = {"Flat", "80Hz", "100Hz", "125Hz", "160Hz", "200Hz", "250Hz",
                                        "315Hz", "400Hz", "500Hz", "630Hz", "800Hz"};
constexpr double kLowHz[kNumLow] = {0.0, 41.09, 51.16, 63.69, 81.07, 100.79, 125.57,
                                    157.70, 200.01, 249.86, 315.27, 401.65};
constexpr int kNumHigh = 15;    // index 14 = Flat
const char* const kHighNames[kNumHigh] = {"630Hz", "800Hz", "1.0k", "1.25k", "1.6k", "2.0k", "2.5k", "3.15k",
                                          "4.0k", "5.0k", "6.3k", "8.0k", "10k", "12.5k", "Flat"};
constexpr double kHighHz[kNumHigh] = {319.74, 409.97, 515.69, 649.72, 842.14, 1068.63, 1356.23, 1747.93,
                                      2286.96, 2960.19, 3910.73, 5294.60, 7170.83, 9998.21, 0.0};
constexpr double kHighAdvanceSec = 1.65 / 48000.0;   // High Damp on: repeats read this much earlier

// Loop filter: z^-1 AP(a) (1 - z1 z^-1)(1 - z2 z^-1) / ((1 - p1 z^-1)(1 - p2 z^-1)),
// zeros outside the unit circle (z = exp(+2 pi f / fs)), AP a first-order
// allpass making the delay at DC kLoopDelaySec. Normalised in prepare().
constexpr double kLoopPoleHz[2] = {9.38, 39.8};
constexpr double kLoopZeroHz[2] = {39.531, 0.929};
constexpr double kLoopDelaySec  = 54.530e-6;

constexpr float kFadeSec = 0.02f;   // crossfade when Time, the tempo, a damp on/off or Mode changes

// ---------------------------------------------------------------------------
// The loop filter as one 3rd-order IIR (numerator after the z^-1).
struct LoopFilter
{
    double b[4] = {0, 0, 0, 0}, a[3] = {0, 0, 0};
    double x[4] = {0, 0, 0, 0}, yv[3] = {0, 0, 0};   // x[0] = last input (the z^-1)

    void design(double rate)
    {
        const double p1 = std::exp(-2 * kPi * kLoopPoleHz[0] / rate), p2 = std::exp(-2 * kPi * kLoopPoleHz[1] / rate);
        const double z1 = std::exp(2 * kPi * kLoopZeroHz[0] / rate), z2 = std::exp(2 * kPi * kLoopZeroHz[1] / rate);
        const double frac = std::fmax(0.0, kLoopDelaySec * rate - 1.0);
        const double ap = (1.0 - frac) / (1.0 + frac);
        const double nz[3] = {1.0, -(z1 + z2), z1 * z2};
        const double dp[3] = {1.0, -(p1 + p2), p1 * p2};
        b[0] = ap * nz[0]; b[1] = ap * nz[1] + nz[0]; b[2] = ap * nz[2] + nz[1]; b[3] = nz[2];
        a[0] = dp[1] + ap; a[1] = dp[2] + ap * dp[1]; a[2] = ap * dp[2];
        // Normalise to 0 dB: mean level (in dB) over 200 Hz .. min(18 kHz, 0.45 fs),
        // the band the Feedback gains are defined on.
        double sum = 0; int n = 0;
        for (double f = 200.0; f <= std::fmin(18000.0, 0.45 * rate); f *= std::pow(2.0, 1.0 / 24.0))
        {
            const double w = -2 * kPi * f / rate;
            double nr = 0, ni = 0, dr = 1, di = 0;
            for (int k = 0; k < 4; ++k) { nr += b[k] * std::cos(w * k); ni += b[k] * std::sin(w * k); }
            for (int k = 0; k < 3; ++k) { dr += a[k] * std::cos(w * (k + 1)); di += a[k] * std::sin(w * (k + 1)); }
            sum += 10.0 * std::log10((nr * nr + ni * ni) / (dr * dr + di * di));
            ++n;
        }
        const double norm = std::pow(10.0, -sum / n / 20.0);
        for (double& v : b) v *= norm;
    }
    void reset() { std::memset(x, 0, sizeof x); std::memset(yv, 0, sizeof yv); }
    // Input: the tap this sample; output uses the previous taps (the z^-1).
    double process(double in)
    {
        const double out = b[0] * x[0] + b[1] * x[1] + b[2] * x[2] + b[3] * x[3]
                         - a[0] * yv[0] - a[1] * yv[1] - a[2] * yv[2];
        x[3] = x[2]; x[2] = x[1]; x[1] = x[0]; x[0] = in;
        yv[2] = yv[1]; yv[1] = yv[0]; yv[0] = out;
        return out;
    }
    void flushDenormals()
    {
        for (double& v : x) if (std::fabs(v) < 1e-30) v = 0;
        for (double& v : yv) if (std::fabs(v) < 1e-30) v = 0;
    }
};

inline float tableLerp(const float* xs, const float* ys, int n, float v)
{
    if (v <= xs[0]) return ys[0];
    for (int i = 0; i + 1 < n; ++i)
        if (v <= xs[i + 1]) return ys[i] + (ys[i + 1] - ys[i]) * (v - xs[i]) / (xs[i + 1] - xs[i]);
    return ys[n - 1];
}

std::vector<std::string> names(const char* const* list, int n)
{
    std::vector<std::string> v;
    for (int i = 0; i < n; ++i) v.emplace_back(list[i]);
    return v;
}

} // namespace

class Echo84 : public mpc::Plugin
{
public:
    Echo84() : mpc::Plugin(makeInfo())
    {
        addParam(mpc::floatParam("level", "Level", -24.0f, 12.0f, 0.0f, "dB", 1));
        addParam(mpc::choiceParam("time", "Time", names(kTimeNames, kNumTimes), kDefaultTime));
        addParam(mpc::intParam("feedback", "Feedback", 0, 99, 40));
        addParam(mpc::intParam("send", "Send", 0, 100, 60));
        addParam(mpc::choiceParam("lowdamp", "Low Damp", names(kLowNames, kNumLow), 0));
        addParam(mpc::choiceParam("highdamp", "High Damp", names(kHighNames, kNumHigh), kNumHigh - 1));
        addParam(mpc::choiceParam("mode", "Mode", {"Single", "Pan"}, 0));

        //                      level time  fb    send  low   high  mode
        addProgram("Default",   {0.0f, 9.0f, 40.0f, 60.0f, 0.0f, 14.0f, 0.0f});
        addProgram("Slapback",  {0.0f, 3.0f, 0.0f, 70.0f, 0.0f, 9.0f, 0.0f});
        addProgram("Dub",       {0.0f, 11.0f, 75.0f, 70.0f, 5.0f, 5.0f, 1.0f});
        addProgram("Ping Pong", {0.0f, 8.0f, 50.0f, 50.0f, 2.0f, 11.0f, 1.0f});
        addProgram("Endless",   {0.0f, 9.0f, 99.0f, 50.0f, 0.0f, 14.0f, 0.0f});
    }

    void prepare(double sampleRate, int maxBlockSize) override
    {
        (void)maxBlockSize;
        rate_ = sampleRate;
        // Longest delay: a whole note at the slowest tempo, plus room.
        const double maxMs = std::floor(60000.0 / kMinBpm * kTimeBeats[kNumTimes - 1]);
        size_ = (int)std::ceil(maxMs * 1e-3 * rate_) + 8;
        line_.assign((size_t)size_, 0.0f);   // the only allocation
        loopA_.design(rate_);
        loopB_.design(rate_);
        advance_ = kHighAdvanceSec * rate_;
        inFadeStep_ = (float)(1.0 / (0.005 * rate_));   // 5 ms fade-in after a reset
        smooth_ = 1.0f - (float)std::exp(-1.0 / (0.02 * rate_));
        fadeStep_ = (float)(1.0 / (kFadeSec * rate_));
        setLatency(0);
        reset();
    }

    void reset() override
    {
        std::fill(line_.begin(), line_.end(), 0.0f);
        w_ = 0;
        loopA_.reset(); loopB_.reset();
        lp_ = 0; hpX_ = hpY_ = 0; apX_ = apY_ = 0;
        const int t = mpc::clamp(getInt(kTime), 0, kNumTimes - 1);
        computeTaps(t, kFallbackBpm, d_, dr_);
        dOld_ = d_; drOld_ = dr_; xfade_ = 1.0f;
        timeFor_ = t; bpmFor_ = kFallbackBpm;
        fb_ = tableLerp(kFbKnob, kFbGain, 5, get(kFeedback));
        send_ = tableLerp(kSendKnob, kSendGain, 6, get(kSend));
        updateDamp();
        highW_ = highOn_ ? 1.0f : 0.0f;
        lowW_ = lowOn_ ? 1.0f : 0.0f;
        panW_ = getInt(kMode) == 1 ? 1.0f : 0.0f;
        inFade_ = 0.0f;
        levelHold_ = (int)(0.05 * rate_);             // ignore the parameter-0 nudge
        level_ = dbToGain(get(kLevel));
    }

    void process(mpc::ProcessContext& ctx) override
    {
        const int n   = ctx.numFrames;
        const int nch = mpc::clamp(ctx.numOutputs, 0, kMaxChannels);
        if (nch == 0 || line_.empty()) return;

        // ----- per block: targets -----------------------------------------
        const float levelT = levelHold_ > 0 ? level_ : dbToGain(get(kLevel));
        levelHold_ = levelHold_ > n ? levelHold_ - n : 0;
        const float fbT   = tableLerp(kFbKnob, kFbGain, 5, get(kFeedback));
        const float sendT = tableLerp(kSendKnob, kSendGain, 6, get(kSend));
        const float panT  = getInt(kMode) == 1 ? 1.0f : 0.0f;
        updateDamp();
        const float highT = highOn_ ? 1.0f : 0.0f, lowT = lowOn_ ? 1.0f : 0.0f;

        // Time follows the host tempo (whenever it reports one).
        double bpm = ctx.transport.tempoValid && ctx.transport.bpm > 0 ? ctx.transport.bpm : kFallbackBpm;
        bpm = std::fmin(kMaxBpm, std::fmax(kMinBpm, bpm));
        const int t = mpc::clamp(getInt(kTime), 0, kNumTimes - 1);
        if ((t != timeFor_ || bpm != bpmFor_) && xfade_ >= 1.0f)
        {
            int d, dr;
            computeTaps(t, bpm, d, dr);
            timeFor_ = t; bpmFor_ = bpm;
            if (d != d_ || dr != dr_)
            {
                // Glide-free change: crossfade from the old taps to the new.
                dOld_ = d_; drOld_ = dr_;
                d_ = d; dr_ = dr;
                xfade_ = 0.0f;
            }
        }

        // ----- per sample --------------------------------------------------
        for (int i = 0; i < n; ++i)
        {
            // In-place processing: read every input of this frame first.
            float in[kMaxChannels] = {0, 0};
            for (int ch = 0; ch < nch; ++ch)
            {
                const bool has = ctx.inputs && ch < ctx.numInputs && ctx.inputs[ch];
                in[ch] = has ? ctx.inputs[ch][i] : (ch > 0 ? in[0] : 0.0f);   // mono in -> both
            }
            if (nch == 1) in[1] = in[0];

            level_ += smooth_ * (levelT - level_);
            fb_    += smooth_ * (fbT - fb_);
            send_  += smooth_ * (sendT - send_);
            highW_ = step(highW_, highT);
            lowW_  = step(lowW_, lowT);
            panW_  = step(panW_, panT);

            // Taps (crossfaded while Time or the tempo changes).
            float y, yr, yAdvInt;
            const float c = xfade_;
            if (c >= 1.0f)
            {
                y = tap(d_); yr = tap(dr_); yAdvInt = tap(advInt(d_));
            }
            else
            {
                y = (1 - c) * tap(dOld_) + c * tap(d_);
                yr = (1 - c) * tap(drOld_) + c * tap(dr_);
                yAdvInt = (1 - c) * tap(advInt(dOld_)) + c * tap(advInt(d_));
                xfade_ = std::fmin(1.0f, xfade_ + fadeStep_);
            }

            // Feedback path. Two versions run side by side and are blended
            // when High Damp turns on or off: Flat uses the tap; High Damp
            // reads 34 us earlier (whole samples here, the fraction through
            // a first-order allpass) and adds the one-pole low-pass.
            const double vFlat = loopA_.process(y);
            const double apOut = apA_ * yAdvInt + apX_ - apA_ * apY_;
            apX_ = yAdvInt; apY_ = apOut;
            lp_ += lpA_ * (loopB_.process(apOut) - lp_);
            double v = vFlat + highW_ * (lp_ - vFlat);
            // Low Damp: DC blocker, blended in the same way.
            const double hp = v - hpX_ + hpQ_ * hpY_;
            hpX_ = v; hpY_ = hp;
            v += lowW_ * (hp - v);

            const float m = 0.5f * (in[0] + in[1]) * inFade_;
            line_[(size_t)w_] = send_ * m + fb_ * (float)v;
            if (++w_ == size_) w_ = 0;

            // Outputs: Single puts the tap on both sides; Pan puts twice the
            // tap on the left and twice the earlier tap on the right.
            const float wetL = y + panW_ * y;
            const float wetR = y + panW_ * (2.0f * yr - y);
            ctx.outputs[0][i] = (in[0] * inFade_ + wetL) * level_;
            if (nch > 1) ctx.outputs[1][i] = (in[1] * inFade_ + wetR) * level_;
            if (inFade_ < 1.0f) inFade_ = std::fmin(1.0f, inFade_ + inFadeStep_);
        }
        loopA_.flushDenormals(); loopB_.flushDenormals();
        if (std::fabs(lp_) < 1e-30) lp_ = 0;
        if (std::fabs(hpY_) < 1e-30) hpY_ = 0;
        if (std::fabs(apY_) < 1e-30) apY_ = 0;
    }

private:
    static mpc::PluginInfo makeInfo()
    {
        mpc::PluginInfo info;
        info.name         = "Echo 84";
        info.vendor       = "uniqid";      // must match plugin.json "manufacturer"
        info.uniqueId     = MPC_FOURCC(kUid[0], kUid[1], kUid[2], kUid[3]);
        info.version      = 1000;
        info.isInstrument = false;
        info.numInputs    = 2;
        info.numOutputs   = 2;
        info.tailSamples  = 48000 * 10;    // repeats can ring for many seconds
        return info;
    }
    static constexpr char kUid[5] = "HMzR";

    static float dbToGain(float dB) { return std::pow(10.0f, dB * 0.05f); }

    float step(float v, float target) const
    {
        if (v < target) return std::fmin(target, v + fadeStep_);
        if (v > target) return std::fmax(target, v - fadeStep_);
        return v;
    }

    float tap(int delay) const
    {
        int r = w_ - delay;
        if (r < 0) r += size_;
        return line_[(size_t)r];
    }

    int advInt(int d) const { return std::max(1, (int)std::floor((double)d - advance_)); }

    // Tap positions (samples at this rate) for a note value and tempo.
    void computeTaps(int t, double bpm, int& d, int& dr) const
    {
        const double ms = std::floor(60000.0 / bpm * kTimeBeats[t] + 1e-9);
        const double s48 = rate_ / 48000.0;
        d  = (int)std::lround(ms * 1e-3 * rate_ - kOffset48 * s48);
        dr = (int)std::lround((std::floor(ms / 2.0 * kPanPerMs) - kOffset48) * s48);
        d  = mpc::clamp(d, 2, size_ - 4);
        dr = mpc::clamp(dr, 2, size_ - 4);
    }

    void updateDamp()
    {
        const int lo = mpc::clamp(getInt(kLowDamp), 0, kNumLow - 1);
        const int hi = mpc::clamp(getInt(kHighDamp), 0, kNumHigh - 1);
        if (lo != lowFor_)
        {
            lowFor_ = lo;
            lowOn_ = lo != 0;
            if (lowOn_) hpQ_ = std::exp(-2 * kPi * kLowHz[lo] / rate_);
        }
        if (hi != highFor_)
        {
            highFor_ = hi;
            highOn_ = hi != kNumHigh - 1;
            if (highOn_) lpA_ = 1.0 - std::exp(-2 * kPi * std::fmin(kHighHz[hi], 0.45 * rate_) / rate_);
            const double frac = std::ceil(advance_) - advance_;   // what the whole-sample read overshoots
            apA_ = (1.0 - frac) / (1.0 + frac);
        }
    }

    double rate_ = 44100.0;
    std::vector<float> line_;
    int    size_ = 0, w_ = 0;
    int    d_ = 1000, dr_ = 500, dOld_ = 1000, drOld_ = 500;
    float  xfade_ = 1.0f, fadeStep_ = 0.001f;
    int    timeFor_ = -1;
    double bpmFor_ = 0;
    double advance_ = 1.5;

    LoopFilter loopA_, loopB_;
    double lp_ = 0, lpA_ = 0.5;
    double hpX_ = 0, hpY_ = 0, hpQ_ = 0.99;
    double apX_ = 0, apY_ = 0, apA_ = 0.5;
    bool   lowOn_ = false, highOn_ = false;
    int    lowFor_ = -1, highFor_ = -1;
    float  highW_ = 0, lowW_ = 0, panW_ = 0;

    float fb_ = 0, send_ = 0;
    float smooth_ = 0.001f, level_ = 1;
    float inFade_ = 1, inFadeStep_ = 0.01f;
    int   levelHold_ = 0;
};

MPC_PLUGIN_ENTRY(Echo84)
