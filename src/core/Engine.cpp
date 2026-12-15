// SPDX-License-Identifier: Apache-2.0
// The render graph: one block at a time, no locks, no allocation, no clock in the signal path.
#include "Engine.hpp"

#include <mach/mach_time.h>

#include <algorithm>
#include <array>
#include <cmath>

using namespace mspatial::core;
using mspatial::hrtf::HrtfSet;
using mspatial::hrtf::Neighbours;
using mspatial::hrtf::NearFieldEntry;

namespace mspatial::core {
namespace {

constexpr float kBaseDelay = 4.0f;               // The interpolator looks four samples ahead.
constexpr float kFilterThreshold = 0.99999f;     // Resynthesise past about 0.25 degrees.
constexpr std::uint32_t kReflectionOrder = 3;
constexpr std::uint32_t kRankInterval = 8;
constexpr float kVoiceHoldMargin = 1.5f;         // About 3.5 dB: a voice in use is only given up to something clearly louder.
constexpr float kMinPitch = 1.0f / 32.0f;        // 8 kHz content on a 192 kHz device, with room for Doppler below it.
constexpr float kMinRate = 1.0f / 64.0f;

inline float dbToGain(float db) noexcept { return std::pow(10.0f, db / 20.0f); }

inline bool finiteBlock(const float* x, std::uint32_t n) noexcept {
    float energy = 0.0f;
    vDSP_svesq(x, 1, &energy, n);  // NaN and infinity survive a sum of squares; a maximum can skip over a NaN.
    return std::isfinite(energy);
}

// Blocks the ambisonic mix keeps decoding after its last input: the binaural decoder's filter length, or a block or two of a speaker matrix.
inline std::uint32_t mixHoldBlocks(const ms_engine& e) noexcept { return e.speakers ? 2 : e.decoder ? e.decoder->partitions + 2 : 0; }

// The head pose for this block, read fresh at its start, and the motion-to-sound statistics. The pose's age is the call's render time
// less its sensor time; render-to-ear is the call's lead to its first frame at the ear, plus the frames between that and this block,
// plus the canceller's modelling delay; for orientation also the lag of the direction smoothing and half a block, to the middle of
// the block where its crossfade from the last filters to the new ones is half done. A timed pose is extrapolated by all of it.
Quat headForBlock(ms_engine& e) noexcept {
    HeadPoseSample pose;
    if (e.headPose.read(pose)) e.lastPose = pose;
    else pose = e.lastPose;
    const double ear = e.callEar + static_cast<double>(e.frame - e.callFirstFrame) / e.rate +
                       (e.crosstalk ? static_cast<double>(e.crosstalk->latencyFrames) / e.rate : 0.0);
    const auto since = [&](std::uint64_t t) { return static_cast<double>(static_cast<std::int64_t>(e.callRender - t)) * e.ticksToSeconds; };
    if (e.crosstalk && e.crosstalk->measuredHostTime) {
        const double age = since(e.crosstalk->measuredHostTime);
        e.cancellerLatency.record(static_cast<float>((age + ear) * 1e3), static_cast<float>(age * 1e3), static_cast<float>(ear * 1e3), 0.0f);
    }
    if (e.speakers || pose.time == 0) return pose.q;
    const double age = since(pose.time);
    // Each source's head-relative direction is smoothed once per block (smoothing_seconds), which lags a steady turn by (1 - a) / a
    // blocks: part of the time to the ear for a head movement.
    const double smoothingLag = e.smoothing > 0.0f && e.smoothing < 1.0f ? (1.0 - e.smoothing) / e.smoothing * e.B / e.rate : 0.0;
    // The block crossfades from the last filters to the new ones, so a new pose is half heard at its middle: the time it is heard.
    const double headEar = ear + smoothingLag + 0.5 * e.B / e.rate;
    Quat q = pose.q;
    float predicted = 0.0f;
    const HeadPredictionSettings& p = e.prediction;
    if (pose.predictable && p.enabled.load(std::memory_order_relaxed) && age < 0.25) {
        const float maxHorizon = p.maxHorizon.load(std::memory_order_relaxed);
        const float horizon = std::clamp(static_cast<float>(age + headEar), 0.0f, maxHorizon);
        q = predictOrientation(q, pose.omega, horizon, p.maxRate.load(std::memory_order_relaxed) * maxHorizon, p.knee.load(std::memory_order_relaxed));
        predicted = horizon * 1e3f;
    }
    e.headLatency.record(static_cast<float>((age + headEar) * 1e3), static_cast<float>(age * 1e3), static_cast<float>(headEar * 1e3), predicted);
    return q;
}

float distanceGain(const ms_source_params& p, float d) noexcept {
    const float ref = std::max(p.ref_distance, 1e-3f);
    switch (p.distance_model) {
        case MS_DISTANCE_INVERSE: {
            const float c = std::clamp(d, ref, std::max(p.max_distance, ref));
            return ref / (ref + p.rolloff * (c - ref));
        }
        case MS_DISTANCE_LINEAR: {
            const float top = std::max(p.max_distance, ref + 1e-3f), c = std::clamp(d, ref, top);
            return std::clamp(1.0f - p.rolloff * (c - ref) / (top - ref), 0.0f, 1.0f);
        }
        case MS_DISTANCE_EXPONENTIAL: {
            const float c = std::clamp(d, ref, std::max(p.max_distance, ref));
            return std::pow(c / ref, -p.rolloff);
        }
        default: return 1.0f;
    }
}

// Ramps the block in place from a to b.
inline void applyRamp(float* x, std::uint32_t n, float a, float b) noexcept {
    if (a == b) {
        if (a != 1.0f) vDSP_vsmul(x, 1, &a, x, 1, n);
        return;
    }
    const float step = (b - a) / static_cast<float>(n);
    for (std::uint32_t i = 0; i < n; ++i) x[i] *= a + step * static_cast<float>(i + 1);
}

inline void cmacPacked(float* __restrict ar, float* __restrict ai, const float* xr, const float* xi, const float* hr, const float* hi, std::uint32_t bins) noexcept {
    ar[0] += xr[0] * hr[0];
    ai[0] += xi[0] * hi[0];
#pragma clang loop vectorize(enable)
    for (std::uint32_t k = 1; k < bins; ++k) {
        ar[k] += xr[k] * hr[k] - xi[k] * hi[k];
        ai[k] += xr[k] * hi[k] + xi[k] * hr[k];
    }
}

inline void interpolateNeighbours(const HrtfSet& set, const Neighbours& n, std::uint32_t ear, float* out) noexcept {
    const std::uint32_t taps = set.taps;
    std::memset(out, 0, taps * sizeof(float));
    for (int i = 0; i < 4; ++i) {
        if (n.weight[i] == 0.0f) continue;
        const float* h = set.filters.data() + (n.index[i] * 2ull + ear) * taps;
        vDSP_vsma(h, 1, &n.weight[i], out, 1, out, 1, taps);
    }
}

inline float interpolateDelay(const HrtfSet& set, const Neighbours& n, std::uint32_t ear) noexcept {
    float sum = 0.0f;
    for (int i = 0; i < 4; ++i) sum += n.weight[i] * set.delays[n.index[i] * 2ull + ear];
    return sum;
}

}  // namespace
}  // namespace mspatial::core

namespace {

bool startCrosstalkSlow(ms_engine& e, const CrosstalkFilter* incoming);

void clearBiquads(RenderSource& s) {
    s.fullBandAir.reset();
    for (Biquad& q : s.stages) q = Biquad{};
    for (float& v : s.stageValue) v = NAN;
}

void resetSource(RenderSource& s) {
    s.state = RenderSource::State::Idle;
    s.buffer = nullptr;
    s.channel = 0;
    s.loop = false;
    s.callback = nullptr;
    s.user = nullptr;
    s.position = 0.0;
    s.seekTarget = 0.0;
    s.scheduled = false;
    s.primed = false;
    s.gain = 0.0f;
    s.dryGain = 0.0f;
    s.octaveReflections = nullptr;
    s.rate = 1.0f;
    s.pan[0] = s.pan[1] = 0.0f;
    s.pullFill = 0;
    s.pullFraction = 0.0f;
    s.pullEnded = false;
    s.contentEnded = false;
    s.tailBlocks = 0;
    s.directMix = 0.0f;
    s.wantDirect = false;
    s.score = 0.0f;
    s.encodeWeight = 0.0f;
    s.peak = 0.0f;
    std::memset(s.encode, 0, sizeof s.encode);
    s.haveSpeakerGain = false;
    s.extentCentre = 1.0f;
    s.extentSpread = 0.0f;
    clearBiquads(s);
}

// Source extent decorrelators: one sparse velvet-noise filter per spread point (Alary, Politis and Valimaki 2017). One tap of
// random sign falls at a random place in each of kExtentTaps equal segments of kExtentHistory frames, with a gain decaying
// 18 dB over the length; the gains are scaled to unit energy, so each point carries the energy of its input. Different
// seeds give filters whose outputs are nearly uncorrelated with each other and with the input, so the spread points neither
// comb with each other nor with the centre.
struct Velvet {
    std::uint32_t delay[kExtentTaps];
    float gain[kExtentTaps];
};
constexpr float constexprSqrt(float x) {
    float r = x > 1.0f ? x : 1.0f;
    for (int i = 0; i < 40; ++i) r = 0.5f * (r + x / r);
    return r;
}
constexpr std::array<Velvet, kExtentPoints> makeVelvet() {
    std::array<Velvet, kExtentPoints> table{};
    std::uint32_t state = 0x2545F491u;
    constexpr std::uint32_t segment = kExtentHistory / kExtentTaps;
    constexpr float decay = 0.87096359f;  // 10^(-18 / 20 / 15): -18 dB from the first tap to the last.
    for (std::uint32_t p = 0; p < kExtentPoints; ++p) {
        float g = 1.0f, energy = 0.0f;
        for (std::uint32_t k = 0; k < kExtentTaps; ++k) {
            state = state * 1664525u + 1013904223u;
            const std::uint32_t place = (state >> 8) % segment;
            state = state * 1664525u + 1013904223u;
            const float sign = (state >> 31) ? -1.0f : 1.0f;
            table[p].delay[k] = 1 + k * segment + place;  // 1 to kExtentHistory: never the current frame itself.
            if (table[p].delay[k] > kExtentHistory) table[p].delay[k] = kExtentHistory;
            table[p].gain[k] = sign * g;
            energy += g * g;
            g *= decay;
        }
        const float scale = 1.0f / constexprSqrt(energy);
        for (float& v : table[p].gain) v *= scale;
    }
    return table;
}
constexpr std::array<Velvet, kExtentPoints> kVelvet = makeVelvet();

void releaseVoice(ms_engine& e, RenderSource& s) {
    if (!s.voice) return;
    e.freeVoices[e.freeVoiceCount++] = static_cast<std::uint32_t>(s.voice - e.voices.data());
    s.voice = nullptr;
    s.voiceDrain = 0;
}

// How long a voice's state keeps sounding once nothing more goes in.
std::uint32_t voiceDrainBlocks(const ms_engine& e, const HrtfVoice& v) {
    const std::uint32_t B = e.B;
    std::uint32_t frames = e.set->taps + static_cast<std::uint32_t>(std::ceil(e.set->maxDelay)) + B;
    float longest = 0.0f;
    for (const HrtfVoice::Tap& t : v.taps)
        if (t.active) longest = std::max(longest, t.delay);
    frames += static_cast<std::uint32_t>(std::ceil(longest));
    return (frames + B - 1) / B + 2;
}

void resetVoiceState(ms_engine& e, HrtfVoice& v) {
    const std::uint32_t B = e.B;
    std::memset(v.input, 0, 2ull * B * sizeof(float));
    std::memset(v.fdlRe, 0, static_cast<std::size_t>(e.maxPartitions) * B * sizeof(float));
    std::memset(v.fdlIm, 0, static_cast<std::size_t>(e.maxPartitions) * B * sizeof(float));
    std::memset(v.delay[0], 0, 2ull * kDelayFrames * sizeof(float));
    std::memset(v.delay[1], 0, 2ull * kDelayFrames * sizeof(float));
    for (float* band : v.bands) std::memset(band, 0, kReflectionFrames * sizeof(float));
    v.fdlHead = 0;
    v.delayWrite = 0;
    v.bandWrite = 0;
    v.delayNow[0] = v.delayNow[1] = 0.0f;
    v.haveFilter = false;
    v.crossfade = false;
    v.lastSet = nullptr;
    v.near[0] = v.near[1] = Biquad{};
    v.nearGain[0] = v.nearGain[1] = 1.0f;
    v.splitLow.clear();
    v.splitHigh.clear();
    for (HrtfVoice::Tap& t : v.taps) t = HrtfVoice::Tap{};
}

void acquireVoice(ms_engine& e, RenderSource& s) {
    if (s.voice || e.freeVoiceCount == 0) return;
    s.voice = &e.voices[e.freeVoices[--e.freeVoiceCount]];
    resetVoiceState(e, *s.voice);
    s.directMix = 0.0f;
}

void processCommands(ms_engine& e) {
    Command c;
    while (e.commands.pop(c)) {
        switch (c.type) {
            case CommandType::SourceReset: {
                RenderSource& s = e.sources[c.index];
                releaseVoice(e, s);
                resetSource(s);
                e.published[c.index].playing.store(0, std::memory_order_relaxed);
                break;
            }
            case CommandType::SourceBuffer: {
                RenderSource& s = e.sources[c.index];
                s.buffer = static_cast<BufferObject*>(c.pointer);
                s.channel = c.a;
                s.loop = c.b != 0;
                s.callback = nullptr;
                break;
            }
            case CommandType::SourceCallback: {
                RenderSource& s = e.sources[c.index];
                s.callback = reinterpret_cast<ms_source_callback>(c.pointer);
                s.user = c.pointer2;
                s.buffer = nullptr;
                break;
            }
            case CommandType::SourcePlay: {
                RenderSource& s = e.sources[c.index];
                if (!s.buffer && !s.callback) break;
                s.state = RenderSource::State::Playing;
                s.scheduled = true;
                s.startFrame = c.frame;
                s.position = 0.0;
                s.pullFill = 0;
                s.pullFraction = 0.0f;
                s.pullEnded = false;
                s.contentEnded = false;
                s.primed = false;
                s.gain = 0.0f;
                s.dryGain = 0.0f;
                clearBiquads(s);
                break;
            }
            case CommandType::SourceStop: {
                RenderSource& s = e.sources[c.index];
                if (s.state == RenderSource::State::Playing) s.state = RenderSource::State::Stopping;
                break;
            }
            case CommandType::SourceSeek: {
                RenderSource& s = e.sources[c.index];
                if (s.scheduled || s.state == RenderSource::State::Idle) s.seekTarget = c.position;
                else s.position = c.position;
                break;
            }
            case CommandType::BedReset: {
                RenderBed& b = e.beds[c.index];
                b.state = RenderBed::State::Idle;
                b.buffer = nullptr;
                b.callback = nullptr;
                b.scheduled = false;
                b.haveRotation = false;
                b.haveGain = false;
                break;
            }
            case CommandType::BedBuffer: {
                RenderBed& b = e.beds[c.index];
                b.buffer = static_cast<BufferObject*>(c.pointer);
                b.callback = nullptr;
                b.loop = c.b != 0;
                b.order = c.a;
                break;
            }
            case CommandType::BedCallback: {
                RenderBed& b = e.beds[c.index];
                b.callback = reinterpret_cast<ms_bed_callback>(c.pointer);
                b.user = c.pointer2;
                b.buffer = nullptr;
                b.order = c.a;
                break;
            }
            case CommandType::BedPlay: {
                RenderBed& b = e.beds[c.index];
                if (!b.buffer && !b.callback) break;
                b.state = RenderBed::State::Playing;
                b.scheduled = true;
                b.startFrame = c.frame;
                b.position = 0;
                b.haveGain = false;
                break;
            }
            case CommandType::BedStop: {
                RenderBed& b = e.beds[c.index];
                if (b.state == RenderBed::State::Playing) b.state = RenderBed::State::Stopping;
                break;
            }
            case CommandType::BusProcessor: {
                RenderBus& b = e.buses[c.index];
                b.processor = reinterpret_cast<ms_bus_processor>(c.pointer);
                b.user = c.pointer2;
                break;
            }
            case CommandType::BlockCallback:
                e.blockCallback = reinterpret_cast<ms_block_callback>(c.pointer);
                e.blockUser = c.pointer2;
                break;
            case CommandType::BufferRetire: {
                auto* buffer = static_cast<BufferObject*>(c.pointer);
                for (std::uint32_t i = 0; i < e.desc.max_sources; ++i)
                    if (e.sources[i].buffer == buffer) {
                        e.sources[i].buffer = nullptr;
                        if (e.sources[i].state == RenderSource::State::Playing) e.sources[i].state = RenderSource::State::Stopping;
                        e.sources[i].contentEnded = true;
                    }
                for (std::uint32_t i = 0; i < e.desc.max_beds; ++i)
                    if (e.beds[i].buffer == buffer) {
                        e.beds[i].buffer = nullptr;
                        e.beds[i].state = RenderBed::State::Idle;
                    }
                (void)e.retired.push({Retired::Kind::Buffer, buffer, nullptr});
                break;
            }
            case CommandType::SetSpeakers: {
                // At a block boundary: the old layout goes back once this block is done with it.
                if (e.retiringLayout) (void)e.retired.push({Retired::Kind::Speakers, const_cast<SpeakerLayout*>(e.retiringLayout), nullptr});
                e.retiringLayout = e.layout;
                e.layout = static_cast<const SpeakerLayout*>(c.pointer);
                e.speakers = e.layout ? e.layout->count() : 0;
                for (std::uint32_t i = 0; i < e.desc.max_sources; ++i) e.sources[i].haveSpeakerGain = false;
                break;
            }
            case CommandType::SetBass: {
                float gain;
                std::memcpy(&gain, &c.b, sizeof gain);
                const float hz = static_cast<float>(c.position);
                if (!c.a) {
                    e.bass = false;
                    break;
                }
                if (!e.bass || hz != e.bassHz) {
                    const Biquad low = designLowpass(hz, 0.70710678f, e.rate), high = designHighpass(hz, 0.70710678f, e.rate);
                    for (auto& stage : e.bassLow) stage.setCoefficients(low);
                    for (auto& side : e.bassHigh)
                        for (auto& stage : side) stage.setCoefficients(high);
                }
                if (!e.bass) {  // From off: fresh filters and no ramp from a gain nobody heard.
                    for (auto& stage : e.bassLow) stage.clear();
                    for (auto& side : e.bassHigh)
                        for (auto& stage : side) stage.clear();
                    e.bassGainFrom = gain;
                }
                e.bass = true;
                e.bassHz = hz;
                e.bassGain = gain;
                break;
            }
            case CommandType::SetCrosstalk: {
                const auto* incoming = static_cast<const CrosstalkFilter*>(c.pointer);
                if (startCrosstalkSlow(e, incoming)) break;
                if (e.retiringCrosstalk) (void)e.retired.push({Retired::Kind::Crosstalk, const_cast<CrosstalkFilter*>(e.retiringCrosstalk), nullptr});
                e.retiringCrosstalk = e.previousCrosstalk;
                e.previousCrosstalk = e.crosstalk;
                e.crosstalk = static_cast<const CrosstalkFilter*>(c.pointer);
                e.crosstalkFade = true;
                e.crosstalkFed = true;
                break;
            }
            case CommandType::SetHrtf: {
                // The old set stays alive through this block's crossfade, and goes back once the block ends.
                if (e.retiringSet) (void)e.retired.push({Retired::Kind::Hrtf, e.retiringSet, nullptr});
                e.retiringSet = const_cast<HrtfSet*>(e.set);
                e.previousDecoder = e.decoder;
                e.set = static_cast<const HrtfSet*>(c.pointer);
                e.decoder = static_cast<const AmbisonicDecoder*>(c.pointer2);
                break;
            }
        }
    }
}

// Reads a mono block at a varying rate from a buffer. position is in frames of content.
void readBuffer(ms_engine& e, RenderSource& s, float* out, float rate0, float rate1) {
    const std::uint32_t B = e.B;
    const BufferObject* buffer = s.buffer;
    if (!buffer || buffer->frames == 0) {
        std::memset(out, 0, B * sizeof(float));
        s.contentEnded = true;
        return;
    }
    const std::uint32_t stride = buffer->channels;
    const float* data = buffer->data.data() + std::min(s.channel, stride - 1);
    const auto frames = static_cast<std::int64_t>(buffer->frames);
    double p = s.position;
    const double step = static_cast<double>(rate1 - rate0) / B;
    double rate = rate0;
    const auto at = [&](std::int64_t i) -> float {
        if (s.loop) {
            i %= frames;
            if (i < 0) i += frames;
            return data[static_cast<std::size_t>(i) * stride];
        }
        return i >= 0 && i < frames ? data[static_cast<std::size_t>(i) * stride] : 0.0f;
    };
    for (std::uint32_t t = 0; t < B; ++t) {
        rate += step;
        if (p < -4.0) {
            out[t] = 0.0f;
        } else {
            const double whole = std::floor(p);
            const auto i = static_cast<std::int64_t>(whole);
            const auto fraction = static_cast<float>(p - whole);
            if (fraction == 0.0f) {
                out[t] = at(i);
            } else {
                float window[8];
                if (i >= 3 && i + 4 < frames && stride == 1) {
                    out[t] = sincSample(data + i, fraction);
                } else {
                    for (int k = 0; k < 8; ++k) window[k] = at(i + k - 3);
                    out[t] = sincSample(window + 3, fraction);
                }
            }
            e.opReal += fraction == 0.0f ? 0 : 16;
        }
        p += rate;
        if (s.loop && p >= static_cast<double>(frames)) p -= static_cast<double>(frames);
    }
    s.position = p;
    if (!s.loop && p >= static_cast<double>(frames) + 4.0) s.contentEnded = true;
}

// Reads a mono block from a callback, through the same interpolator.
void readCallback(ms_engine& e, RenderSource& s, float* out, float rate0, float rate1) {
    const std::uint32_t B = e.B;
    constexpr std::uint32_t kHistory = 8;  // Frames behind the read head, for the interpolator.
    std::uint32_t t = 0;
    if (s.position < 0.0) {  // Scheduled inside this block, or held back by propagation delay.
        const auto lead = std::min<std::uint32_t>(B, static_cast<std::uint32_t>(std::ceil(-s.position)));
        std::memset(out, 0, lead * sizeof(float));
        s.position += lead;
        t = lead;
        if (t == B) return;
    }
    const std::uint32_t remaining = B - t;
    const std::uint32_t capacity = 5 * B + 32;
    if (rate0 == 1.0f && rate1 == 1.0f && s.pullFraction == 0.0f && s.pullFill == 0) {
        const std::uint32_t got = s.pullEnded ? 0 : s.callback(s.user, out + t, remaining);
        if (got < remaining) {
            std::memset(out + t + got, 0, (remaining - got) * sizeof(float));
            s.pullEnded = true;
            s.contentEnded = true;
        }
        s.position += got;
        return;
    }
    if (s.pullFill == 0) {  // Interpolation begins: silence behind the first sample.
        std::memset(s.pull, 0, kHistory * sizeof(float));
        s.pullFill = kHistory;
    }
    const double step = static_cast<double>(rate1 - rate0) / B;
    double total = 0.0, rate = rate0;
    for (std::uint32_t i = 0; i < remaining; ++i) {
        rate += step;
        total += rate;
    }
    // Frames from the read head to the end of this block, plus the interpolator's look-ahead.
    const auto need = static_cast<std::uint32_t>(std::ceil(s.pullFraction + total)) + 5;
    if (s.pullFill < kHistory + need) {
        const std::uint32_t want = std::min(kHistory + need - s.pullFill, capacity - s.pullFill);
        const std::uint32_t got = s.pullEnded ? 0 : s.callback(s.user, s.pull + s.pullFill, want);
        if (got < want) {
            std::memset(s.pull + s.pullFill + got, 0, (want - got) * sizeof(float));
            s.pullEnded = true;
        }
        s.pullFill += want;
    }
    double p = s.pullFraction;
    rate = rate0;
    for (; t < B; ++t) {
        rate += step;
        const double whole = std::floor(p);
        const std::uint32_t i = kHistory + static_cast<std::uint32_t>(whole);
        out[t] = i + 4 < s.pullFill ? sincSample(s.pull + i, static_cast<float>(p - whole)) : 0.0f;
        p += rate;
    }
    e.opReal += 16ull * remaining;
    s.position += p - s.pullFraction;
    const auto advance = std::min<std::uint32_t>(static_cast<std::uint32_t>(std::floor(p)), s.pullFill - kHistory);
    std::memmove(s.pull, s.pull + advance, (s.pullFill - advance) * sizeof(float));
    s.pullFill -= advance;
    s.pullFraction = static_cast<float>(p - std::floor(p));
    if (s.pullEnded) s.contentEnded = true;  // The read head has passed everything the source gave.
}

// Updates one filter stage if its parameter moved, in steps inside the block so a sweep stays smooth.
template <class Design>
inline void updateStage(RenderSource& s, int stage, float value, float tolerance, Design&& design) {
    if (s.stageValue[stage] == s.stageValue[stage] && std::fabs(value - s.stageValue[stage]) < tolerance) return;
    s.stageValue[stage] = value;
    s.stages[stage].setCoefficients(design());
}

void processStages(ms_engine& e, RenderSource& s, float* x) {
    for (Biquad& q : s.stages) {
        if (q.identityCoefficients() && q.silentState()) continue;
        q.process(x, e.B);
        e.opReal += 5ull * e.B;
    }
}

void synthesiseFilter(ms_engine& e, HrtfVoice& v, const Neighbours& left, const Neighbours& right) {
    const std::uint32_t B = e.B;
    const HrtfSet& set = *e.set;
    const std::uint32_t partitions = (set.taps + B - 1) / B;
    const std::uint32_t slot = 1 - v.current;
    float* time = e.scratch.data() + 8ull * B;      // [512]
    float* padded = time + 512;                     // [2 B]
    for (std::uint32_t ear = 0; ear < 2; ++ear) {
        interpolateNeighbours(set, ear == 0 ? left : right, ear, time);
        for (std::uint32_t p = 0; p < partitions; ++p) {
            const std::uint32_t begin = p * B, count = std::min(B, set.taps - begin);
            std::memcpy(padded, time + begin, count * sizeof(float));
            std::memset(padded + count, 0, (2 * B - count) * sizeof(float));
            const std::size_t at = (static_cast<std::size_t>(slot) * 2 + ear) * e.maxPartitions * B + static_cast<std::size_t>(p) * B;
            e.fft.forward(padded, v.filterRe + at, v.filterIm + at);
        }
    }
    e.opForward += 2ull * partitions;
    e.opReal += 8ull * set.taps;
    ++e.opUpdates;
    v.partitions[slot] = partitions;
    v.current = slot;
}

void convolve(ms_engine& e, const HrtfVoice& v, std::uint32_t slot, std::uint32_t ear, float* out) {
    const std::uint32_t B = e.B, P = v.partitions[slot];
    float* accRe = e.scratch.data() + 2ull * B;
    float* accIm = accRe + B;
    std::memset(accRe, 0, 2ull * B * sizeof(float));
    const float* hr = v.filterRe + (static_cast<std::size_t>(slot) * 2 + ear) * e.maxPartitions * B;
    const float* hi = v.filterIm + (static_cast<std::size_t>(slot) * 2 + ear) * e.maxPartitions * B;
    for (std::uint32_t p = 0; p < P; ++p) {
        const std::uint32_t at = (v.fdlHead + e.maxPartitions - p) % e.maxPartitions;
        cmacPacked(accRe, accIm, v.fdlRe + static_cast<std::size_t>(at) * B, v.fdlIm + static_cast<std::size_t>(at) * B,
                   hr + static_cast<std::size_t>(p) * B, hi + static_cast<std::size_t>(p) * B, B);
    }
    e.opSpectrum += static_cast<std::uint64_t>(P) * B;
    e.fft.inverse(accRe, accIm, out);
    ++e.opInverse;
}

// One ear's delay line: writes the block, reads with a delay moving linearly across the block, adds to the bus.
void delayEar(ms_engine& e, HrtfVoice& v, std::uint32_t ear, const float* in, float target, float* bus) {
    const std::uint32_t B = e.B;
    float* line = v.delay[ear];
    const std::uint32_t write = v.delayWrite;
    for (std::uint32_t t = 0; t < B; ++t) {
        const std::uint32_t at = (write + t) & (kDelayFrames - 1);
        line[at] = in[t];
        line[at + kDelayFrames] = in[t];
    }
    const float from = v.delayNow[ear];
    const float limit = static_cast<float>(kDelayFrames - B - 16) - kBaseDelay;
    const float to = std::min(target, limit);
    const float step = (to - from) / static_cast<float>(B);
    for (std::uint32_t t = 0; t < B; ++t) {
        const float d = from + step * static_cast<float>(t + 1) + kBaseDelay;
        const float whole = std::ceil(d);
        const float fraction = whole - d;  // Position = write + t - whole + fraction
        const auto index = (write + t + 2 * kDelayFrames - static_cast<std::uint32_t>(whole)) & (kDelayFrames - 1);
        bus[t] += fraction == 0.0f ? line[index] : sincSample(line + index + (index < 4 ? kDelayFrames : 0), fraction);
    }
    e.opReal += 16ull * B;
    v.delayNow[ear] = to;
}

constexpr float kMaxTapLevel = 1e6f;  // Far above any mix, and 64 taps at this level cannot overflow it.

void renderReflections(ms_engine& e, HrtfVoice& v, const SourceSnapshot& snap, const float* dry, float product) {
    const std::uint32_t B = e.B;
    float* low = e.scratch.data();
    float* high = low + B;
    bool anyActive = snap.reflectionCount > 0;
    for (const HrtfVoice::Tap& t : v.taps) anyActive = anyActive || t.active;
    if (!anyActive) return;
    std::memcpy(low, dry, B * sizeof(float));
    std::memcpy(high, dry, B * sizeof(float));
    v.splitLow.process(low, B);
    v.splitHigh.process(high, B);
    for (std::uint32_t t = 0; t < B; ++t) {
        const std::uint32_t at = (v.bandWrite + t) & (kReflectionFrames - 1);
        v.bands[0][at] = low[t];
        v.bands[2][at] = high[t];
        v.bands[1][at] = dry[t] - low[t] - high[t];
    }
    e.opReal += 12ull * B;
    const std::uint32_t order = std::min(e.desc.ambisonic_order, kReflectionOrder), channels = (order + 1) * (order + 1);
    if (channels <= 1 && order == 0) {
        v.bandWrite = (v.bandWrite + B) & (kReflectionFrames - 1);
        return;
    }
    float* mixed = e.scratch.data();
    const float invB = 1.0f / static_cast<float>(B);
    for (std::uint32_t i = 0; i < MS_MAX_REFLECTION_TAPS; ++i) {
        HrtfVoice::Tap& tap = v.taps[i];
        const bool used = i < snap.reflectionCount;
        if (!used && !tap.active) continue;
        float gainTarget[3] = {0, 0, 0};
        float encodeTarget[16] = {};
        float delayTarget = tap.delay;
        if (used) {
            const ms_reflection_tap& input = snap.reflections[i];
            for (int b = 0; b < 3; ++b) gainTarget[b] = input.gain[b] * product;  // Into the ambisonic mix, outside the bus's own signal.
            delayTarget = std::clamp(input.delay_seconds * e.rate, 1.0f, static_cast<float>(kReflectionFrames - B - 8));
            const Vec3 world = normalized(Vec3(input.direction));
            const Vec3 rel{dot(world, e.right), dot(world, e.up), dot(world, e.back)};
            encodeDirection(headToAmbisonic(rotate(e.headFrom, rel)), order, encodeTarget);
        } else {
            std::memcpy(encodeTarget, tap.encode, sizeof encodeTarget);
        }
        if (!tap.active) {  // A new path starts at its own delay, silently.
            tap.delay = delayTarget;
            std::memcpy(tap.encode, encodeTarget, sizeof encodeTarget);
            tap.gain[0] = tap.gain[1] = tap.gain[2] = 0.0f;
            tap.active = true;
        }
        const float delayStep = (delayTarget - tap.delay) * invB;
        const float g0 = tap.gain[0], g1 = tap.gain[1], g2 = tap.gain[2];
        const float s0 = (gainTarget[0] - g0) * invB, s1 = (gainTarget[1] - g1) * invB, s2 = (gainTarget[2] - g2) * invB;
        for (std::uint32_t t = 0; t < B; ++t) {
            const float ft = static_cast<float>(t);
            const float d = tap.delay + delayStep * ft;
            const float whole = std::ceil(d), fraction = whole - d;
            const std::uint32_t a = (v.bandWrite + t + kReflectionFrames - static_cast<std::uint32_t>(whole)) & (kReflectionFrames - 1);
            const std::uint32_t b = (a + 1) & (kReflectionFrames - 1);
            const float lo = v.bands[0][a] + fraction * (v.bands[0][b] - v.bands[0][a]);
            const float mi = v.bands[1][a] + fraction * (v.bands[1][b] - v.bands[1][a]);
            const float hi = v.bands[2][a] + fraction * (v.bands[2][b] - v.bands[2][a]);
            mixed[t] = (g0 + s0 * ft) * lo + (g1 + s1 * ft) * mi + (g2 + s2 * ft) * hi;
        }
        // The ambisonic mix is shared, so a tap is checked before it. A limit, not only finiteness: finite taps can still overflow the sum.
        float tapLevel = 0.0f;
        vDSP_maxmgv(mixed, 1, &tapLevel, B);
        if (!finiteBlock(mixed, B) || tapLevel > kMaxTapLevel) {
            std::memset(mixed, 0, B * sizeof(float));
            gainTarget[0] = gainTarget[1] = gainTarget[2] = 0.0f;
            e.stats.faults.fetch_add(1, std::memory_order_relaxed);
        }
        for (std::uint32_t c = 0; c < channels; ++c) {
            const float from = tap.encode[c], step = (encodeTarget[c] - from) * invB;
            float* mix = e.shMix.data() + static_cast<std::size_t>(c) * B;
#pragma clang loop vectorize(enable)
            for (std::uint32_t t = 0; t < B; ++t) mix[t] += mixed[t] * (from + step * static_cast<float>(t));
        }
        e.opReal += (9ull + channels) * B;
        tap.delay = delayTarget;
        tap.gain[0] = gainTarget[0];
        tap.gain[1] = gainTarget[1];
        tap.gain[2] = gainTarget[2];
        std::memcpy(tap.encode, encodeTarget, sizeof encodeTarget);
        if (!used) tap.active = false;
    }
    e.shActiveBlocks = mixHoldBlocks(e);
    v.bandWrite = (v.bandWrite + B) & (kReflectionFrames - 1);
}

void renderOctaveReflections(ms_engine &e, RenderSource &source, const SourceSnapshot &snap, const float *dry, float product) {
    auto *state = snap.octaveReflectionState;
    if (!state) {
        source.octaveReflections = nullptr;
        return;
    }
    if (source.octaveReflections != state) {
        std::fill_n(state->history.data(), 8ull * kReflectionFrames, 0.f);
        state->write = 0;
        for (auto &tap : state->taps)
            tap = {};
        for (auto &pair : state->low)
            for (auto &q : pair)
                q.clear();
        for (auto &pair : state->high)
            for (auto &q : pair)
                q.clear();
        for (auto &q : state->allpass)
            q.clear();
        source.octaveReflections = state;
    }
    bool active = snap.octaveReflectionCount > 0;
    for (const auto &tap : state->taps)
        active = active || tap.active;
    if (!active)
        return;
    const unsigned B = e.B;
    const auto section = [](Biquad &q, float x) {
        q.process(&x, 1);
        return x;
    };
    for (unsigned t = 0; t < B; ++t) {
        float rest = dry[t];
        unsigned compensation = 0;
        const unsigned at = (state->write + t) & (kReflectionFrames - 1);
        for (unsigned k = 0; k < 7; ++k) {
            float low = section(state->low[k][1], section(state->low[k][0], rest));
            rest = section(state->high[k][1], section(state->high[k][0], rest));
            for (unsigned j = k + 1; j < 7; ++j)
                low = section(state->allpass[compensation++], low);
            state->history[std::size_t(k) * kReflectionFrames + at] = low;
        }
        state->history[7ull * kReflectionFrames + at] = rest;
    }
    e.opReal += 245ull * B; // 28 crossover and 21 phase-compensation biquads.
    const unsigned order = std::min(e.desc.ambisonic_order, kReflectionOrder), channels = (order + 1) * (order + 1);
    const float invB = 1.f / B;
    float *mixed = e.scratch.data();
    for (unsigned i = 0; i < MS_MAX_REFLECTION_TAPS; ++i) {
        auto &tap = state->taps[i];
        const bool used = i < snap.octaveReflectionCount;
        if (!used && !tap.active)
            continue;
        float target[8]{}, encode[16]{};
        float delay = tap.delay;
        if (used) {
            const auto &input = snap.octaveReflections[i];
            for (unsigned b = 0; b < 8; ++b)
                target[b] = input.gain[b] * product;
            delay = std::clamp(input.delay_seconds * e.rate, 1.f, float(kReflectionFrames - B - 8));
            const Vec3 world = normalized(Vec3(input.direction));
            const Vec3 rel{dot(world, e.right), dot(world, e.up), dot(world, e.back)};
            encodeDirection(headToAmbisonic(rotate(e.headFrom, rel)), order, encode);
        } else
            std::copy_n(tap.encode, 16, encode);
        if (!tap.active) {
            tap.delay = delay;
            std::copy_n(encode, 16, tap.encode);
            std::fill_n(tap.gain, 8, 0.f);
            tap.active = true;
        }
        for (unsigned t = 0; t < B; ++t) {
            const float progress = float(t) * invB, d = tap.delay + (delay - tap.delay) * progress;
            const float whole = std::ceil(d), fraction = whole - d;
            const unsigned a = (state->write + t + kReflectionFrames - unsigned(whole)) & (kReflectionFrames - 1),
                           b = (a + 1) & (kReflectionFrames - 1);
            float sum = 0;
            for (unsigned k = 0; k < 8; ++k) {
                const float *line = state->history.data() + std::size_t(k) * kReflectionFrames;
                sum += (tap.gain[k] + (target[k] - tap.gain[k]) * progress) * (line[a] + fraction * (line[b] - line[a]));
            }
            mixed[t] = sum;
        }
        float peak = 0;
        vDSP_maxmgv(mixed, 1, &peak, B);
        if (!finiteBlock(mixed, B) || peak > kMaxTapLevel) {
            std::fill_n(mixed, B, 0.f);
            std::fill_n(target, 8, 0.f);
            e.stats.faults.fetch_add(1, std::memory_order_relaxed);
        }
        for (unsigned c = 0; c < channels; ++c) {
            float *mix = e.shMix.data() + std::size_t(c) * B;
            for (unsigned t = 0; t < B; ++t)
                mix[t] += mixed[t] * (tap.encode[c] + (encode[c] - tap.encode[c]) * float(t) * invB);
        }
        tap.delay = delay;
        std::copy_n(target, 8, tap.gain);
        std::copy_n(encode, 16, tap.encode);
        if (!used)
            tap.active = false;
        e.opReal += (24ull + channels) * B;
    }
    state->write = (state->write + B) & (kReflectionFrames - 1);
    e.shActiveBlocks=mixHoldBlocks(e);
}

void renderDirect(ms_engine& e, RenderSource& s, const SourceSnapshot& snap, const float* mono, float mixFrom, float mixTo, float distance, Vec3 direction) {
    const std::uint32_t B = e.B;
    HrtfVoice& v = *s.voice;
    const ms_source_params& p = snap.params;
    const HrtfSet& set = *e.set;

    // Overlap-save: the block joins the second half of the window.
    std::memcpy(v.input, v.input + B, B * sizeof(float));
    std::memcpy(v.input + B, mono, B * sizeof(float));
    applyRamp(v.input + B, B, mixFrom, mixTo);
    v.fdlHead = (v.fdlHead + 1) % e.maxPartitions;
    e.fft.forward(v.input, v.fdlRe + static_cast<std::size_t>(v.fdlHead) * B, v.fdlIm + static_cast<std::size_t>(v.fdlHead) * B);
    ++e.opForward;

    // Parallax: close to the head each ear sees its own direction. The two merge smoothly further out.
    const float radius = set.headRadius;
    Vec3 dirL = direction, dirR = direction;
    const bool near = p.near_field > 0.0f && distance < set.distance;
    if (near) {
        // The set already holds the parallax of its measured distance, so the offset fades out as the source reaches it.
        const Vec3 position = direction * std::max(distance, radius * 1.1f);
        const float offset = radius * p.near_field * (1.0f - distance / set.distance);
        dirL = normalized(position - Vec3{-offset, 0.0f, 0.0f});
        dirR = normalized(position - Vec3{offset, 0.0f, 0.0f});
    }
    const bool firstBlock = !v.haveFilter;
    if (!v.haveFilter || v.lastSet != &set || dot(dirL, v.lastDirection[0]) < kFilterThreshold || dot(dirR, v.lastDirection[1]) < kFilterThreshold) {
        Neighbours nL, nR;
        set.query(dirL, nL);
        if (near) set.query(dirR, nR);
        else nR = nL;
        const bool first = !v.haveFilter;
        synthesiseFilter(e, v, nL, nR);
        v.crossfade = !first;
        v.haveFilter = true;
        v.lastSet = &set;
        v.lastDirection[0] = dirL;
        v.lastDirection[1] = dirR;
        v.delayNow[0] = first ? interpolateDelay(set, nL, 0) : v.delayNow[0];
        v.delayNow[1] = first ? interpolateDelay(set, nR, 1) : v.delayNow[1];
        v.delayTarget[0] = interpolateDelay(set, nL, 0);
        v.delayTarget[1] = interpolateDelay(set, nR, 1);
    } else {
        v.crossfade = false;
    }

    const float scale = e.inverseScale;
    float* newer = e.scratch.data() + 4ull * B;  // [2 B]
    float* older = e.scratch.data() + 6ull * B;  // [2 B]
    float* earOut = e.scratch.data();            // [B]
    RenderBus& bus = e.buses[std::min<std::uint32_t>(p.bus ? (p.bus & 0xffffu) - 1 : 0, e.desc.max_buses - 1)];
    for (std::uint32_t ear = 0; ear < 2; ++ear) {
        convolve(e, v, v.current, ear, newer);
        if (v.crossfade) {
            convolve(e, v, 1 - v.current, ear, older);
            const float* ramp = e.crossfadeRamp.data();
#pragma clang loop vectorize(enable)
            for (std::uint32_t t = 0; t < B; ++t) earOut[t] = scale * (newer[B + t] * ramp[t] + older[B + t] * (1.0f - ramp[t]));
            e.opReal += 2ull * B;
        } else {
            vDSP_vsmul(newer + B, 1, &scale, earOut, 1, B);
            e.opReal += B;
        }
        // The near-field shelf from the sphere model; gain on the high band, a shelf for what rises below it.
        float gainTo = 1.0f;
        bool shelf = false;
        if (near) {
            const float angle = std::acos(std::clamp(direction.x * (ear == 0 ? -1.0f : 1.0f), -1.0f, 1.0f));
            const NearFieldEntry entry = set.nearField(distance / radius, angle);
            gainTo = dbToGain(entry.hfDb * p.near_field);
            v.near[ear].setCoefficients(designFirstOrderLowShelf(entry.cornerHz, (entry.dcDb - entry.hfDb) * p.near_field, e.rate));
            shelf = true;
        } else if (!v.near[ear].identityCoefficients()) {
            v.near[ear].setCoefficients(Biquad{});
            shelf = true;
        }
        if (shelf || !v.near[ear].silentState()) {
            v.near[ear].process(earOut, B);
            e.opReal += 5ull * B;
        }
        applyRamp(earOut, B, firstBlock ? gainTo : v.nearGain[ear], gainTo);
        v.nearGain[ear] = gainTo;
        delayEar(e, v, ear, earOut, v.delayTarget[ear], ear == 0 ? bus.left : bus.right);
    }
    v.delayWrite = (v.delayWrite + B) & (kDelayFrames - 1);
}

// A source on speakers: amplitude panning between the nearest ones, straight into the speaker mix with the gain of its bus chain, as the
// ambisonic mix takes it. Distance and air are already in the signal; head-related cues have no place on speakers.
void renderSpeakers(ms_engine& e, RenderSource& s, const float* mono, float mixFrom, float mixTo, Vec3 direction, std::uint32_t busIndex) {
    const std::uint32_t B = e.B, N = e.speakers;
    float target[kMaxSpeakers];
    e.layout->pan(direction, target);
    if (!s.haveSpeakerGain) {
        std::memcpy(s.speakerGain, target, N * sizeof(float));
        s.haveSpeakerGain = true;
    }
    const float product = e.busProduct[busIndex], productFrom = e.busProductFrom[busIndex];
    const float invB = 1.0f / static_cast<float>(B);
    for (std::uint32_t k = 0; k < N; ++k) {
        const float from = s.speakerGain[k] * mixFrom * productFrom, to = target[k] * mixTo * product;
        s.speakerGain[k] = target[k];
        if (from == 0.0f && to == 0.0f) continue;
        const float step = (to - from) * invB;
        float* out = e.speakerMix.data() + static_cast<std::size_t>(k) * B;
#pragma clang loop vectorize(enable)
        for (std::uint32_t t = 0; t < B; ++t) out[t] += mono[t] * (from + step * static_cast<float>(t + 1));
    }
    e.opReal += static_cast<std::uint64_t>(N) * B;
}

// Energy at the ears (or speakers) of white noise encoded into the mix with gains a, for keeping a wide source as loud as
// a point. 0 when nothing decodes the mix.
float mixEnergy(const ms_engine& e, const float* a) noexcept {
    if (e.speakers) {
        const std::uint32_t C = std::min(e.C, e.layout->decodeChannels());
        float sum = 0.0f;
        for (std::uint32_t k = 0; k < e.speakers; ++k) {
            float feed = 0.0f;
            vDSP_dotpr(e.layout->decodeRow(k), 1, a, 1, &feed, C);
            sum += feed * feed;
        }
        return sum;
    }
    if (!e.decoder) return 0.0f;
    const std::uint32_t C = std::min(e.C, e.decoder->channels);
    float sum = 0.0f;
    for (std::uint32_t i = 0; i < C; ++i) {
        float row = 0.0f;
        vDSP_dotpr(e.decoder->gram + static_cast<std::size_t>(i) * kMaxChannels, 1, a, 1, &row, C);
        sum += a[i] * row;
    }
    return sum;
}

// The spread part of a wide source: kExtentPoints decorrelated copies of its signal, encoded into the ambisonic mix at
// directions evenly across its width around its own direction. Each point is blurred to a cap (the order weights of a
// uniform spherical cap), so the spread has no sharp image of its own, and the spread's gain is set so the spread carries
// `fraction` of the energy a point at the centre would put at the ears. The history holds this block at kExtentHistory.
void renderExtent(ms_engine& e, RenderSource& s, float extentDegrees, float fraction, Vec3 direction, float productFrom, float product,
                  bool starting) {
    const std::uint32_t B = e.B, C = e.C, order = e.desc.ambisonic_order;
    const float extent = std::clamp(extentDegrees, 0.0f, 180.0f) * (kPi / 180.0f);
    const float spreadFrom = starting ? -1.0f : s.extentSpread;  // -1: no ramp on the first block.
    const bool fresh = starting || s.extentSpread == 0.0f;

    // Cap weights per degree: g_n = (P_{n-1}(x) - P_{n+1}(x)) / ((2n + 1)(1 - x)), x = cos of the cap's half-angle.
    float taper[kMaxOrder + 1];
    const float half = kExtentBlur * 0.5f * extent, x = std::cos(half);
    if (half < 1e-3f) {
        for (float& g : taper) g = 1.0f;
    } else {
        float legendre[kMaxOrder + 3];
        legendre[0] = 1.0f;
        legendre[1] = x;
        for (std::uint32_t n = 1; n + 1 < kMaxOrder + 3; ++n)
            legendre[n + 1] = ((2.0f * n + 1.0f) * x * legendre[n] - static_cast<float>(n) * legendre[n - 1]) / static_cast<float>(n + 1);
        taper[0] = 1.0f;
        for (std::uint32_t n = 1; n <= kMaxOrder; ++n) taper[n] = (legendre[n - 1] - legendre[n + 1]) / ((2.0f * n + 1.0f) * (1.0f - x));
    }

    // The width lies in the plane of the direction and the head's up axis; overhead, it falls back to left-right.
    Vec3 tangent = cross(Vec3{0.0f, 1.0f, 0.0f}, direction);
    tangent = length(tangent) > 1e-3f ? normalized(tangent) : Vec3{1.0f, 0.0f, 0.0f};
    float encodeTarget[kExtentPoints][kMaxChannels];
    float spreadEnergy = 0.0f;
    for (std::uint32_t k = 0; k < kExtentPoints; ++k) {
        // Ends included: at 180 degrees the points lie at -90, -30, 30 and 90 from the centre.
        const float angle = (static_cast<float>(k) / static_cast<float>(kExtentPoints - 1) - 0.5f) * extent;
        encodeDirection(headToAmbisonic(direction * std::cos(angle) + tangent * std::sin(angle)), order, encodeTarget[k]);
        for (std::uint32_t c = 0; c < C; ++c) encodeTarget[k][c] *= taper[static_cast<std::uint32_t>(std::sqrt(static_cast<float>(c) + 0.5f))];
        spreadEnergy += mixEnergy(e, encodeTarget[k]);
    }
    float centre[kMaxChannels];
    encodeDirection(headToAmbisonic(direction), order, centre);
    const float centreEnergy = mixEnergy(e, centre);
    // Decorrelated points add in energy.
    const float spreadTo = fraction <= 0.0f ? 0.0f
                           : spreadEnergy > 1e-12f && centreEnergy > 0.0f ? std::sqrt(fraction * centreEnergy / spreadEnergy)
                                                                          : std::sqrt(fraction / static_cast<float>(kExtentPoints));
    const float from = spreadFrom < 0.0f ? spreadTo : spreadFrom;
    s.extentSpread = spreadTo;

    float* point = e.scratch.data() + 13ull * B + 512;  // [B], clear of the source's own blocks.
    const float* now = s.extentHistory + kExtentHistory;
    const float invB = 1.0f / static_cast<float>(B);
    for (std::uint32_t k = 0; k < kExtentPoints; ++k) {
        const Velvet& v = kVelvet[k];
        std::memset(point, 0, B * sizeof(float));
        for (std::uint32_t t = 0; t < kExtentTaps; ++t) vDSP_vsma(now - v.delay[t], 1, &v.gain[t], point, 1, point, 1, B);
        if (fresh) std::memcpy(s.extentEncode[k], encodeTarget[k], C * sizeof(float));  // New to the mix: no pan sweep.
        for (std::uint32_t c = 0; c < C; ++c) {
            const float a = s.extentEncode[k][c] * from * productFrom, b = encodeTarget[k][c] * spreadTo * product, step = (b - a) * invB;
            float* mix = e.shMix.data() + static_cast<std::size_t>(c) * B;
#pragma clang loop vectorize(enable)
            for (std::uint32_t t = 0; t < B; ++t) mix[t] += point[t] * (a + step * static_cast<float>(t + 1));
            s.extentEncode[k][c] = encodeTarget[k][c];
        }
    }
    std::memmove(s.extentHistory, s.extentHistory + B, kExtentHistory * sizeof(float));
    e.opReal += static_cast<std::uint64_t>(kExtentPoints) * (kExtentTaps + 2ull * C) * B;
    e.shActiveBlocks = mixHoldBlocks(e);
}

void renderSource(ms_engine& e, std::uint32_t index) {
    RenderSource& s = e.sources[index];
    SourcePublished& out = e.published[index];
    if (s.state == RenderSource::State::Idle) return;
    const std::uint32_t B = e.B;
    const SourceSnapshot& snap = e.frameSources[index];
    const ms_source_params& p = snap.params;

    if (s.scheduled) {
        if (s.startFrame >= e.frame + B) return;
        s.scheduled = false;
        const double offset = s.startFrame > e.frame ? static_cast<double>(s.startFrame - e.frame) : 0.0;
        s.position = s.seekTarget - offset;
        s.seekTarget = 0.0;
    }

    const Vec3 world = Vec3(p.position) - e.listener->position;
    const Vec3 rel{dot(world, e.right), dot(world, e.up), dot(world, e.back)};
    const Vec3 head = p.mode == MS_SPATIAL_PAN ? Vec3{0, 0, -1} : rotate(e.headFrom, rel);
    const float rate = e.rate;
    const float alpha = e.smoothing;
    const bool starting = !s.primed;
    if (starting) {
        s.smoothed = head;
        s.primed = true;
        if (p.propagation_delay) s.position -= static_cast<double>(length(world)) / e.desc.speed_of_sound * rate;
    } else {
        s.smoothed = s.smoothed + (head - s.smoothed) * alpha;
    }
    const float distance = length(s.smoothed);
    const Vec3 direction = normalized(s.smoothed);
    s.smoothedDirection = direction;

    // Pitch: Doppler from the velocities along the line between listener and source.
    float rateTo = std::clamp(p.pitch, kMinPitch, 4.0f);
    if (p.doppler > 0.0f && p.mode != MS_SPATIAL_PAN) {
        const Vec3 toSource = normalized(world);
        const float c = e.desc.speed_of_sound, limit = 0.9f * c;
        const float vs = std::clamp(dot(p.velocity, toSource) * p.doppler, -limit, limit);
        const float vl = std::clamp(dot(e.listener->velocity, toSource) * p.doppler, -limit, limit);
        rateTo *= (c + vl) / (c + vs);
    }
    rateTo = std::clamp(rateTo, kMinRate, 4.0f);
    const float rateFrom = starting ? rateTo : s.rate;
    s.rate = rateTo;

    float* mono = e.scratch.data() + 8ull * B + 512 + 2ull * B;
    if (s.state == RenderSource::State::Tail) std::memset(mono, 0, B * sizeof(float));
    else if (s.callback) readCallback(e, s, mono, rateFrom, rateTo);
    else readBuffer(e, s, mono, rateFrom, rateTo);

    // A callback may hand us anything; one bad sample must not poison the filters.
    if (!finiteBlock(mono, B)) {
        std::memset(mono, 0, B * sizeof(float));
        clearBiquads(s);
        e.stats.faults.fetch_add(1, std::memory_order_relaxed);
    }

    // Sends hear the source itself, as the reflections do. The filters, EQ and air are the path to the listener, so a source
    // behind a door still excites the room it stands in. They do share the source's gain, distance and directivity.
    bool sending = false;
    for (std::uint32_t i = 0; i < MS_MAX_SENDS; ++i) sending = sending || (p.send_bus[i] && p.send_gain[i] != 0.0f);
    float* send = mono + 2ull * B;
    if (sending) std::memcpy(send, mono, B * sizeof(float));

    float* dry = mono + B;  // The signal the reflections hear: before occlusion and distance.
    std::memcpy(dry, mono, B * sizeof(float));
    const float dryTo = s.state == RenderSource::State::Stopping ? 0.0f : p.gain;
    applyRamp(dry, B, starting ? dryTo : s.dryGain, dryTo);
    s.dryGain = dryTo;

    updateStage(s, RenderSource::HighPass, p.highpass_hz, 0.5f, [&] { return p.highpass_hz > 0.0f ? designHighpass(p.highpass_hz, 0.7071f, rate) : Biquad{}; });
    updateStage(s, RenderSource::LowPass, p.lowpass_hz, 0.5f, [&] { return p.lowpass_hz > 0.0f ? designLowpass(p.lowpass_hz, 0.7071f, rate) : Biquad{}; });
    updateStage(s, RenderSource::EqLow, p.eq_low_db, 0.05f, [&] { return p.eq_low_db != 0.0f ? designLowShelf(400.0f, p.eq_low_db, rate) : Biquad{}; });
    updateStage(s, RenderSource::EqMid, p.eq_mid_db, 0.05f, [&] { return p.eq_mid_db != 0.0f ? designPeak(1000.0f, 0.7f, p.eq_mid_db, rate) : Biquad{}; });
    updateStage(s, RenderSource::EqHigh, p.eq_high_db, 0.05f, [&] { return p.eq_high_db != 0.0f ? designHighShelf(2500.0f, p.eq_high_db, rate) : Biquad{}; });

    float directivity = 1.0f, rearAmount = 0.0f;
    if ((p.directivity_alpha > 0.0f || p.directivity_hf_db != 0.0f) && p.mode != MS_SPATIAL_PAN) {
        const float cosine = dot(normalized(Vec3(p.forward)), normalized(Vec3{} - world));
        const float pattern = std::fabs((1.0f - p.directivity_alpha) + p.directivity_alpha * cosine);
        directivity = std::pow(pattern, std::max(p.directivity_sharpness, 0.0f));
        rearAmount = 0.5f * (1.0f - cosine);
    }
    if (!e.stages.airBank && p.air_absorption > 0.0f && p.mode != MS_SPATIAL_PAN) {
        const float amount = p.air_absorption * distance;
        const float shelf1 = -e.airTable[0] * amount, shelf2 = -e.airTable[1] * amount;
        updateStage(s, RenderSource::Air1, shelf1, 0.05f, [&] { return shelf1 < -0.02f ? designHighShelf(kAirShelfHz[0], shelf1, rate) : Biquad{}; });
        updateStage(s, RenderSource::Air2, shelf2, 0.05f, [&] { return shelf2 < -0.02f ? designHighShelf(kAirShelfHz[1], shelf2, rate) : Biquad{}; });
    } else {
        updateStage(s, RenderSource::Air1, 0.0f, 0.05f, [&] { return Biquad{}; });
        updateStage(s, RenderSource::Air2, 0.0f, 0.05f, [&] { return Biquad{}; });
    }
    const float rearDb = rearAmount * p.directivity_hf_db;
    updateStage(s, RenderSource::Rear, rearDb, 0.05f, [&] { return rearDb != 0.0f ? designHighShelf(2000.0f, rearDb, rate) : Biquad{}; });
    processStages(e, s, mono);
    if (e.stages.airBank && p.air_absorption > 0.0f && p.mode != MS_SPATIAL_PAN) {
        s.fullBandAir.process(*e.stages.airBank, p.air_absorption * distance, mono, B);
        e.opReal += std::uint64_t(B) * AirAbsorptionBank::taps;
    } else if (s.fullBandAir.ready) s.fullBandAir.reset();

    const float distanceFactor = p.mode == MS_SPATIAL_PAN ? 1.0f : distanceGain(p, distance);
    float gainTo = std::max(p.gain * distanceFactor * directivity, 0.0f);
    if (s.state == RenderSource::State::Stopping) gainTo = 0.0f;
    const float gainFrom = starting ? gainTo : s.gain;
    applyRamp(mono, B, gainFrom, gainTo);
    if (sending) applyRamp(send, B, gainFrom, gainTo);
    s.gain = gainTo;
    s.score = gainTo;
    e.opReal += B;

    // Everything is checked before it can reach a shared bus, so only this source pays for a bad parameter or filter.
    if (!finiteBlock(mono, B) || !finiteBlock(dry, B) || (sending && !finiteBlock(send, B))) {
        std::memset(mono, 0, 3ull * B * sizeof(float));
        clearBiquads(s);
        s.gain = s.dryGain = 0.0f;
        e.stats.faults.fetch_add(1, std::memory_order_relaxed);
    }

    float level = 0.0f;
    vDSP_maxmgv(mono, 1, &level, B);
    s.peak = level;

    for (std::uint32_t i = 0; i < MS_MAX_SENDS; ++i) {
        const float g = p.send_gain[i];
        if (!p.send_bus[i] || g == 0.0f) continue;
        RenderBus& bus = e.buses[std::min<std::uint32_t>((p.send_bus[i] & 0xffffu) - 1, e.desc.max_buses - 1)];
        vDSP_vsma(send, 1, &g, bus.left, 1, bus.left, 1, B);
        vDSP_vsma(send, 1, &g, bus.right, 1, bus.right, 1, B);
        e.opReal += 2ull * B;
    }

    const std::uint32_t busIndex = std::min<std::uint32_t>(p.bus ? (p.bus & 0xffffu) - 1 : 0, e.desc.max_buses - 1);
    // Independent source-owned octave path: direct-voice promotion/demotion never
    // drops its reflections or changes their gain. Legacy taps remain voice-owned.
    if (p.mode != MS_SPATIAL_PAN && (snap.octaveReflectionState || s.octaveReflections))
        renderOctaveReflections(e, s, snap, dry, e.busProduct[busIndex]);
    // Source extent. A point source, the default, skips all of it and renders exactly as it always has.
    const bool canSpread = p.mode != MS_SPATIAL_PAN && e.C > 0;
    if (!canSpread) {
        s.extentCentre = 1.0f;
        s.extentSpread = 0.0f;
    }
    const bool wide = canSpread && (p.extent_degrees > 0.0f || s.extentSpread > 0.0f);
    float fraction = 0.0f;  // Of the energy that goes to the spread points.
    if (wide) {
        fraction = std::sin(0.5f * kPi / 180.0f * std::clamp(p.extent_degrees, 0.0f, 180.0f));
        const float centreTo = std::sqrt(1.0f - fraction);
        if (starting || s.extentSpread == 0.0f) std::memset(s.extentHistory, 0, kExtentHistory * sizeof(float));
        std::memcpy(s.extentHistory + kExtentHistory, mono, B * sizeof(float));
        applyRamp(mono, B, starting ? centreTo : s.extentCentre, centreTo);
        s.extentCentre = centreTo;
        e.opReal += B;
    }
    if (p.mode == MS_SPATIAL_PAN) {
        RenderBus& bus = e.buses[busIndex];
        const float angle = (std::clamp(p.pan, -1.0f, 1.0f) + 1.0f) * 0.25f * kPi;
        const float toL = std::cos(angle), toR = std::sin(angle);
        const float fromL = starting ? toL : s.pan[0], fromR = starting ? toR : s.pan[1];
        const float stepL = (toL - fromL) / static_cast<float>(B), stepR = (toR - fromR) / static_cast<float>(B);
        for (std::uint32_t t = 0; t < B; ++t) {
            bus.left[t] += mono[t] * (fromL + stepL * static_cast<float>(t + 1));
            bus.right[t] += mono[t] * (fromR + stepR * static_cast<float>(t + 1));
        }
        s.pan[0] = toL;
        s.pan[1] = toR;
        e.opReal += 2ull * B;
    } else {
        // Direct or shared mix. A voice gained or lost crosses over in one block.
        bool direct = p.mode == MS_SPATIAL_HRTF && s.wantDirect && (e.set || e.speakers);
        if (direct && !s.voice) acquireVoice(e, s);
        direct = direct && s.voice;
        if (direct && starting) s.directMix = 1.0f;
        const float mixFrom = s.directMix, mixTo = direct ? 1.0f : 0.0f;
        if (s.voice) {
            // A demoted voice stops taking input but keeps its state, so its filter tail and every reflection already in the
            // delay lines ring out. The voice is free again after that, and a promotion in the meantime simply resumes it.
            if (mixTo > 0.0f) s.voiceDrain = 0;
            else if (mixFrom > 0.0f) s.voiceDrain = voiceDrainBlocks(e, *s.voice);
            if (e.speakers) renderSpeakers(e, s, mono, mixFrom, mixTo, direction, busIndex);
            else renderDirect(e, s, snap, mono, mixFrom, mixTo, distance, direction);
            applyRamp(dry, B, mixFrom, mixTo);
            renderReflections(e, *s.voice, snap, dry, e.busProduct[busIndex]);
            if (mixTo == 0.0f && (s.voiceDrain == 0 || --s.voiceDrain == 0)) releaseVoice(e, s);
        }
        s.directMix = mixTo;
        const float bedTo = 1.0f - mixTo;
        const float bedFrom = starting ? bedTo : (1.0f - mixFrom) * s.encodeWeight;
        if (e.C > 0 && (bedFrom > 0.0f || bedTo > 0.0f)) {
            float encodeTarget[kMaxChannels];
            const std::uint32_t order = e.desc.ambisonic_order;
            encodeDirection(headToAmbisonic(direction), order, encodeTarget);
            const float product = e.busProduct[busIndex], productFrom = e.busProductFrom[busIndex];
            const float invB = 1.0f / static_cast<float>(B);
            if (s.encodeWeight == 0.0f) std::memcpy(s.encode, encodeTarget, e.C * sizeof(float));  // New to the mix: no pan sweep.
            for (std::uint32_t c = 0; c < e.C; ++c) {
                const float from = s.encode[c] * bedFrom * productFrom, to = encodeTarget[c] * bedTo * product, step = (to - from) * invB;
                float* mix = e.shMix.data() + static_cast<std::size_t>(c) * B;
#pragma clang loop vectorize(enable)
                for (std::uint32_t t = 0; t < B; ++t) mix[t] += mono[t] * (from + step * static_cast<float>(t + 1));
                s.encode[c] = encodeTarget[c];
            }
            e.opReal += static_cast<std::uint64_t>(e.C) * 2 * B;
            s.encodeWeight = bedTo > 0.0f ? 1.0f : 0.0f;
            e.shActiveBlocks = mixHoldBlocks(e);
        }
        if (wide) renderExtent(e, s, p.extent_degrees, fraction, direction, e.busProductFrom[busIndex], e.busProduct[busIndex], starting);
    }

    // Finished content rings through the filters, then the source goes idle.
    bool ending = s.contentEnded || s.state == RenderSource::State::Stopping;
    if (ending && s.state != RenderSource::State::Tail) {
        s.state = RenderSource::State::Tail;
        bool anyTap = snap.reflectionCount > 0 || snap.octaveReflectionCount > 0;
        if (s.octaveReflections)
            for (const auto& tap : s.octaveReflections->taps) anyTap = anyTap || tap.active;
        if (s.voice)
            for (const HrtfVoice::Tap& t : s.voice->taps) anyTap = anyTap || t.active;
        s.tailBlocks = e.maxPartitions + (kDelayFrames + B - 1) / B + (anyTap ? kReflectionFrames / B : 0);
        s.contentEnded = true;
    } else if (s.state == RenderSource::State::Tail) {
        if (s.tailBlocks == 0 || --s.tailBlocks == 0) {
            s.state = RenderSource::State::Idle;
            releaseVoice(e, s);
        }
    }
    out.playing.store(s.state != RenderSource::State::Idle, std::memory_order_relaxed);
    out.direct.store(s.voice != nullptr && s.directMix > 0.0f, std::memory_order_relaxed);
    out.position.store(s.position, std::memory_order_relaxed);
    out.level.store(level, std::memory_order_relaxed);
}

void rotationToHead(ms_engine& e, const BedSnapshot& snap, float m[9]) {
    // A bed-frame ambisonic vector -> head-frame ambisonic vector. Conversions: ambisonic (x, y, z) = (-hz, -hx, hy).
    const Quat orientation = normalized(snap.orientation);
    const auto column = [&](Vec3 ambisonicAxis) {
        const Vec3 bedHead{-ambisonicAxis.y, ambisonicAxis.z, -ambisonicAxis.x};
        Vec3 world = rotate(orientation, bedHead);
        Vec3 head = world;
        if (!snap.headLocked) {
            const Vec3 rel{dot(world, e.right), dot(world, e.up), dot(world, e.back)};
            head = rotate(e.headFrom, rel);
        }
        return headToAmbisonic(head);
    };
    const Vec3 cx = column({1, 0, 0}), cy = column({0, 1, 0}), cz = column({0, 0, 1});
    m[0] = cx.x; m[1] = cy.x; m[2] = cz.x;
    m[3] = cx.y; m[4] = cy.y; m[5] = cz.y;
    m[6] = cx.z; m[7] = cy.z; m[8] = cz.z;
}

void renderBed(ms_engine& e, std::uint32_t index) {
    RenderBed& b = e.beds[index];
    if (b.state == RenderBed::State::Idle) return;
    const std::uint32_t B = e.B;
    if (b.scheduled) {
        if (b.startFrame >= e.frame + B) return;
        b.scheduled = false;
        b.position = b.startFrame > e.frame ? -static_cast<std::int64_t>(b.startFrame - e.frame) : 0;
    }
    const BedSnapshot& snap = e.frameBeds[index];
    const std::uint32_t order = std::min(b.order, e.desc.ambisonic_order);
    const std::uint32_t channels = (order + 1) * (order + 1);
    float* in = e.shInput.data();  // [channels][B]
    bool ended = false;
    if (b.callback) {
        std::uint32_t lead = 0;
        if (b.position < 0) {
            lead = std::min<std::uint32_t>(B, static_cast<std::uint32_t>(-b.position));
            b.position += lead;
        }
        float* interleaved = e.shInput.data() + static_cast<std::size_t>(kMaxChannels) * B;
        const std::uint32_t sourceChannels = (b.order + 1) * (b.order + 1);
        std::memset(interleaved, 0, static_cast<std::size_t>(B) * sourceChannels * sizeof(float));
        if (B > lead) {
            const std::uint32_t got = b.callback(b.user, interleaved + static_cast<std::size_t>(lead) * sourceChannels, sourceChannels, B - lead);
            if (got < B - lead) ended = true;
        }
        for (std::uint32_t c = 0; c < channels; ++c) {
            float* target = in + static_cast<std::size_t>(c) * B;
            for (std::uint32_t t = 0; t < B; ++t) target[t] = interleaved[static_cast<std::size_t>(t) * sourceChannels + c];
        }
    } else if (b.buffer) {
        const BufferObject& buffer = *b.buffer;
        const std::uint32_t stride = buffer.channels;
        const auto frames = static_cast<std::int64_t>(buffer.frames);
        for (std::uint32_t c = 0; c < channels; ++c) {
            float* target = in + static_cast<std::size_t>(c) * B;
            const float* data = buffer.data.data() + c;
            std::int64_t position = b.position;
            for (std::uint32_t t = 0; t < B; ++t) {
                if (b.loop && position >= frames) position -= frames;
                target[t] = position >= 0 && position < frames && c < stride ? data[position * stride] : 0.0f;
                ++position;
            }
        }
        b.position += B;
        if (b.loop) { if (b.position >= frames) b.position -= frames; }
        else if (b.position >= frames) ended = true;
    } else {
        ended = true;
    }
    // Content is arbitrary. A bad block must not reach the decoder's history, which would mute the mix for its whole length.
    if (!finiteBlock(in, channels * B)) {
        std::memset(in, 0, static_cast<std::size_t>(channels) * B * sizeof(float));
        e.stats.faults.fetch_add(1, std::memory_order_relaxed);
    }

    float next[kRotationCells], matrix[9];
    rotationToHead(e, snap, matrix);
    e.rotation.compute(matrix, order, next);
    if (!b.haveRotation) {
        std::memcpy(b.rotation, next, sizeof(float) * kRotationCells);
        b.haveRotation = true;
    }
    float gainTo = b.state == RenderBed::State::Stopping ? 0.0f : snap.gain;
    const float gainFrom = b.haveGain ? b.gain : gainTo;
    b.haveGain = true;
    const float invB = 1.0f / static_cast<float>(B);
    const float product = e.busProduct[snap.bus], productFrom = e.busProductFrom[snap.bus];
    std::size_t cell = 0;
    for (std::uint32_t l = 0; l <= order; ++l) {
        const std::uint32_t size = 2 * l + 1;
        for (std::uint32_t i = 0; i < size; ++i) {
            float* mix = e.shMix.data() + static_cast<std::size_t>(l * l + i) * B;
            for (std::uint32_t j = 0; j < size; ++j, ++cell) {
                const float from = b.rotation[cell] * gainFrom * productFrom, to = next[cell] * gainTo * product;
                if (std::fabs(from) < 1e-7f && std::fabs(to) < 1e-7f) continue;
                const float step = (to - from) * invB;
                const float* source = in + static_cast<std::size_t>(l * l + j) * B;
#pragma clang loop vectorize(enable)
                for (std::uint32_t t = 0; t < B; ++t) mix[t] += source[t] * (from + step * static_cast<float>(t + 1));
                e.opReal += B;
            }
        }
    }
    std::memcpy(b.rotation, next, cell * sizeof(float));
    b.gain = gainTo;
    e.shActiveBlocks = mixHoldBlocks(e);
    if (ended || b.state == RenderBed::State::Stopping) b.state = RenderBed::State::Idle;
}

void decodeMix(ms_engine& e) {
    if (e.speakers) {
        // AllRAD: one matrix row per speaker, no filters and no latency.
        if (e.shActiveBlocks == 0 || e.C == 0) return;
        --e.shActiveBlocks;
        const std::uint32_t B = e.B, C = std::min(e.C, e.layout->decodeChannels());
        for (std::uint32_t k = 0; k < e.speakers; ++k) {
            const float* row = e.layout->decodeRow(k);
            float* out = e.speakerMix.data() + static_cast<std::size_t>(k) * B;
            for (std::uint32_t c = 0; c < C; ++c)
                if (row[c] != 0.0f) vDSP_vsma(e.shMix.data() + static_cast<std::size_t>(c) * B, 1, &row[c], out, 1, out, 1, B);
        }
        e.opReal += static_cast<std::uint64_t>(e.speakers) * C * B;
        return;
    }
    if (!e.decoder || e.shActiveBlocks == 0) return;
    --e.shActiveBlocks;
    const std::uint32_t B = e.B, C = e.C;
    const AmbisonicDecoder& decoder = *e.decoder;
    e.shFdlHead = (e.shFdlHead + 1) % decoder.partitions;
    for (std::uint32_t c = 0; c < C; ++c) {
        float* window = e.shInput.data() + static_cast<std::size_t>(kMaxChannels) * B * 2 + static_cast<std::size_t>(c) * 2 * B;
        std::memcpy(window, window + B, B * sizeof(float));
        std::memcpy(window + B, e.shMix.data() + static_cast<std::size_t>(c) * B, B * sizeof(float));
        const std::size_t at = (static_cast<std::size_t>(c) * decoder.partitions + e.shFdlHead) * B;
        e.fft.forward(window, e.shFdlRe.data() + at, e.shFdlIm.data() + at);
    }
    e.opForward += C;
    float* accRe = e.scratch.data() + 2ull * B;
    float* accIm = accRe + B;
    float* time = e.scratch.data() + 4ull * B;
    float* older = e.scratch.data() + 6ull * B;
    const auto accumulate = [&](const AmbisonicDecoder& d, std::uint32_t ear) {
        std::memset(accRe, 0, 2ull * B * sizeof(float));
        for (std::uint32_t c = 0; c < std::min(C, d.channels); ++c)
            for (std::uint32_t p = 0; p < d.partitions; ++p) {
                const std::uint32_t age = (e.shFdlHead + decoder.partitions - std::min(p, decoder.partitions - 1)) % decoder.partitions;
                const std::size_t at = (static_cast<std::size_t>(c) * decoder.partitions + age) * B;
                cmacPacked(accRe, accIm, e.shFdlRe.data() + at, e.shFdlIm.data() + at, d.spectrumRe(ear, c, p), d.spectrumIm(ear, c, p), B);
            }
        e.opSpectrum += static_cast<std::uint64_t>(C) * d.partitions * B;
    };
    float* out[2] = {e.buses[0].left, e.buses[0].right};
    for (std::uint32_t ear = 0; ear < 2; ++ear) {
        accumulate(decoder, ear);
        e.fft.inverse(accRe, accIm, time);
        ++e.opInverse;
        if (e.previousDecoder) {
            accumulate(*e.previousDecoder, ear);
            e.fft.inverse(accRe, accIm, older);
            ++e.opInverse;
            const float* ramp = e.crossfadeRamp.data();
            for (std::uint32_t t = 0; t < B; ++t) out[ear][t] += e.inverseScale * (time[B + t] * ramp[t] + older[B + t] * (1.0f - ramp[t]));
        } else {
            vDSP_vsma(time + B, 1, &e.inverseScale, out[ear], 1, out[ear], 1, B);
        }
    }
}

// A canceller change that crosses over in more than one block (either filter's fadeBlocks): it starts a fade, replaces a target that has
// not played yet, or waits for the fade under way (replacing any filter already waiting). False leaves a one-block change to the caller.
bool startCrosstalkSlow(ms_engine& e, const CrosstalkFilter* incoming) {
    const auto blocks = [](const CrosstalkFilter* f) { return f ? f->fadeBlocks : 1u; };
    const bool slow = blocks(incoming) > 1 || blocks(e.crosstalk) > 1 || (e.crosstalkFade && e.crosstalkFadeTotal > 1);
    if (!slow) {
        e.crosstalkFadeDone = 0;
        e.crosstalkFadeTotal = 1;
        return false;
    }
    const auto retire = [&e](const CrosstalkFilter* f) {
        if (!f) return;
        if (e.retiringCrosstalk) (void)e.retired.push({Retired::Kind::Crosstalk, const_cast<CrosstalkFilter*>(e.retiringCrosstalk), nullptr});
        e.retiringCrosstalk = f;
    };
    e.crosstalkFed = true;
    if (e.crosstalkFade && e.crosstalkFadeDone > 0) {  // Mid-fade: wait.
        if (e.crosstalkPending) retire(e.pendingCrosstalk);
        e.pendingCrosstalk = incoming;
        e.crosstalkPending = true;
        return true;
    }
    if (e.crosstalkFade) retire(e.crosstalk);  // The target never played: replace it, keep fading from what plays.
    else {
        retire(e.previousCrosstalk);
        e.previousCrosstalk = e.crosstalk;
    }
    e.crosstalkFadeTotal = std::max(blocks(incoming), blocks(e.previousCrosstalk));
    e.crosstalk = incoming;
    e.crosstalkFade = true;
    e.crosstalkFadeDone = 0;
    return true;
}

// One speaker's feed: both channels' histories through that speaker's filters, or its own channel when there is no filter.
void crosstalkSpeaker(ms_engine& e, const CrosstalkFilter* f, std::uint32_t speaker, const float* dry, float* out) {
    const std::uint32_t B = e.B;
    if (!f) {
        std::memcpy(out, dry + static_cast<std::size_t>(speaker) * B, B * sizeof(float));
        return;
    }
    float* accRe = e.scratch.data() + 2ull * B;
    float* accIm = accRe + B;
    float* time = e.scratch.data() + 4ull * B;
    std::memset(accRe, 0, 2ull * B * sizeof(float));
    const std::uint32_t P = e.crosstalkPartitions;
    for (std::uint32_t channel = 0; channel < 2; ++channel)
        for (std::uint32_t p = 0; p < f->partitions; ++p) {
            const std::size_t at = (static_cast<std::size_t>(channel) * P + (e.crosstalkHead + P - p) % P) * B;
            const std::size_t h = ((static_cast<std::size_t>(speaker) * 2 + channel) * f->partitions + p) * B;
            cmacPacked(accRe, accIm, e.crosstalkFdlRe.data() + at, e.crosstalkFdlIm.data() + at, f->re.data() + h, f->im.data() + h, B);
        }
    e.opSpectrum += 2ull * f->partitions * B;
    e.fft.inverse(accRe, accIm, time);
    ++e.opInverse;
    vDSP_vsmul(time + B, 1, &e.inverseScale, out, 1, B);
}

// Crosstalk cancellation on the stereo master: each speaker takes both channels through its two filters. A change of filter, which a
// moving head brings several times a second, crosses over in one block.
void cancelCrosstalk(ms_engine& e, float* left, float* right) {
    if (!e.crosstalkFed) return;
    const std::uint32_t B = e.B, P = e.crosstalkPartitions;
    float* dry = e.crosstalkOut.data();  // [left, right] then [new left, new right] then [old left, old right]
    std::memcpy(dry, left, B * sizeof(float));
    std::memcpy(dry + B, right, B * sizeof(float));
    e.crosstalkHead = (e.crosstalkHead + 1) % P;
    for (std::uint32_t channel = 0; channel < 2; ++channel) {
        float* window = e.crosstalkWindow.data() + static_cast<std::size_t>(channel) * 2 * B;
        std::memcpy(window, window + B, B * sizeof(float));
        std::memcpy(window + B, dry + static_cast<std::size_t>(channel) * B, B * sizeof(float));
        const std::size_t at = (static_cast<std::size_t>(channel) * P + e.crosstalkHead) * B;
        e.fft.forward(window, e.crosstalkFdlRe.data() + at, e.crosstalkFdlIm.data() + at);
    }
    e.opForward += 2;
    if (!e.crosstalk && !e.crosstalkFade) return;  // Off: the master stays as it is, and the history keeps filling.
    float* now = dry + 2ull * B;
    float* then = dry + 4ull * B;
    for (std::uint32_t speaker = 0; speaker < 2; ++speaker) {
        crosstalkSpeaker(e, e.crosstalk, speaker, dry, now + static_cast<std::size_t>(speaker) * B);
        if (e.crosstalkFade) {
            crosstalkSpeaker(e, e.previousCrosstalk, speaker, dry, then + static_cast<std::size_t>(speaker) * B);
            const float* ramp = e.crossfadeRamp.data();
            float* n = now + static_cast<std::size_t>(speaker) * B;
            const float* o = then + static_cast<std::size_t>(speaker) * B;
            if (e.crosstalkFadeTotal > 1) {  // sin^2 over all the fade's blocks.
                const float span = static_cast<float>(e.crosstalkFadeTotal * B), base = static_cast<float>(e.crosstalkFadeDone * B);
                for (std::uint32_t t = 0; t < B; ++t) {
                    const float s = std::sin(0.5f * kPi * (base + static_cast<float>(t) + 0.5f) / span), g = s * s;
                    n[t] = n[t] * g + o[t] * (1.0f - g);
                }
            } else
                for (std::uint32_t t = 0; t < B; ++t) n[t] = n[t] * ramp[t] + o[t] * (1.0f - ramp[t]);
        }
    }
    std::memcpy(left, now, B * sizeof(float));
    std::memcpy(right, now + B, B * sizeof(float));
    if (e.crosstalkFade && ++e.crosstalkFadeDone >= e.crosstalkFadeTotal) {
        e.crosstalkFade = false;
        if (e.previousCrosstalk) {
            if (e.retiringCrosstalk) (void)e.retired.push({Retired::Kind::Crosstalk, const_cast<CrosstalkFilter*>(e.retiringCrosstalk), nullptr});
            e.retiringCrosstalk = e.previousCrosstalk;
        }
        e.previousCrosstalk = nullptr;
        if (e.crosstalkPending) {  // What arrived during the fade crosses over now.
            e.crosstalkPending = false;
            if (!startCrosstalkSlow(e, e.pendingCrosstalk)) {
                e.previousCrosstalk = e.crosstalk;
                e.crosstalk = e.pendingCrosstalk;
                e.crosstalkFade = true;
            }
            e.pendingCrosstalk = nullptr;
        }
    }
    if (e.retiringCrosstalk && e.retired.push({Retired::Kind::Crosstalk, const_cast<CrosstalkFilter*>(e.retiringCrosstalk), nullptr})) e.retiringCrosstalk = nullptr;
}

void rankVoices(ms_engine& e) {
    // Keep the loudest sources in direct convolution. Stable, so the ranking is a pure function of the state.
    std::uint32_t count = 0;
    for (std::uint32_t i = 0; i < e.desc.max_sources; ++i) {
        RenderSource& s = e.sources[i];
        s.wantDirect = false;
        if (s.state == RenderSource::State::Idle || e.frameSources[i].params.mode != MS_SPATIAL_HRTF) continue;
        e.ranking[count++] = i;
        if (!s.primed) {  // Nothing rendered yet to score it by, so what it will be: a new sound must not take a voice for free.
            const ms_source_params& p = e.frameSources[i].params;
            s.score = std::max(p.gain * distanceGain(p, length(Vec3(p.position) - e.listener->position)), 0.0f);
        }
    }
    const std::uint32_t keep = std::min(count, e.desc.max_hrtf_voices);
    const RenderSource* sources = e.sources.data();
    const auto rankOf = [sources](std::uint32_t i) {
        const RenderSource& s = sources[i];
        return s.voice && s.directMix > 0.0f ? s.score * kVoiceHoldMargin : s.score;
    };
    std::partial_sort(e.ranking.data(), e.ranking.data() + keep, e.ranking.data() + count, [rankOf](std::uint32_t a, std::uint32_t b) {
        const float scoreA = rankOf(a), scoreB = rankOf(b);
        return scoreA != scoreB ? scoreA > scoreB : a < b;
    });
    for (std::uint32_t i = 0; i < keep; ++i) e.sources[e.ranking[i]].wantDirect = true;
}

void mixBuses(ms_engine& e) {
    const std::uint32_t B = e.B;
    for (std::uint32_t i = e.desc.max_buses; i-- > 0;) {
        RenderBus& bus = e.buses[i];
        if (!bus.used) continue;
        const BusSnapshot& snap = e.frameBuses[i];
        if (snap.highpass != bus.highpassHz) {
            bus.highpassHz = snap.highpass;
            const Biquad q = snap.highpass > 0.0f ? designHighpass(snap.highpass, 0.7071f, e.rate) : Biquad{};
            bus.highpass[0].setCoefficients(q);
            bus.highpass[1].setCoefficients(q);
        }
        if (snap.lowpass != bus.lowpassHz) {
            bus.lowpassHz = snap.lowpass;
            const Biquad q = snap.lowpass > 0.0f ? designLowpass(snap.lowpass, 0.7071f, e.rate) : Biquad{};
            bus.lowpass[0].setCoefficients(q);
            bus.lowpass[1].setCoefficients(q);
        }
        float* channels[2] = {bus.left, bus.right};
        for (int c = 0; c < 2; ++c) {
            if (!bus.highpass[c].identityCoefficients()) bus.highpass[c].process(channels[c], B);
            if (!bus.lowpass[c].identityCoefficients()) bus.lowpass[c].process(channels[c], B);
            applyRamp(channels[c], B, bus.primed ? bus.gain : snap.gain, snap.gain);
        }
        bus.gain = snap.gain;
        bus.primed = true;
        if (bus.processor) bus.processor(bus.user, bus.left, bus.right, B, e.frame);
        if (i && i == e.stages.stereoBus && e.stages.headphones() && !e.speakers)
            ms_virtualizer_process(e.virtualizer.get(), channels, B);
        if (!i && e.stages.floor && e.stages.headphones())
            ms_room_floor_process(e.floor.get(), bus.left, bus.right, B, e.frame);
        // The last gate before a shared sum: a bad child bus loses its own block, and the master keeps everything else.
        if (i != 0 && (!finiteBlock(bus.left, B) || !finiteBlock(bus.right, B))) {
            std::memset(bus.left, 0, B * sizeof(float));
            std::memset(bus.right, 0, B * sizeof(float));
            for (int c = 0; c < 2; ++c) {
                bus.highpass[c].clear();
                bus.lowpass[c].clear();
            }
            e.stats.faults.fetch_add(1, std::memory_order_relaxed);
        }
        if (i != 0) {
            RenderBus& parent = e.buses[bus.parent];
            vDSP_vadd(parent.left, 1, bus.left, 1, parent.left, 1, B);
            vDSP_vadd(parent.right, 1, bus.right, 1, parent.right, 1, B);
        }
    }
}

void renderBlock(ms_engine& e, float* const* outs, std::uint32_t outCount) {
    const std::uint32_t B = e.B;
    processCommands(e);  // Commands before the snapshot: any command read has its snapshot already published.
    if (e.blockCallback) e.blockCallback(e.blockUser, B, e.frame);
    e.triple.acquire();
    const std::uint32_t r = e.triple.readIndex();
    e.listener = &e.snapListener[r];
    e.stages = e.snapStages[r];
    e.frameSources = e.snapSources[r].data();
    e.frameBeds = e.snapBeds[r].data();
    e.frameBuses = e.snapBuses[r].data();

    const ListenerSnapshot& l = *e.listener;
    const Vec3 forward = normalized(l.forward);
    e.right = normalized(cross(forward, l.up), {1, 0, 0});
    e.up = cross(e.right, forward);
    e.back = forward * -1.0f;
    e.headFrom = conjugate(headForBlock(e));
    if (e.speakers) {
        e.headFrom = Quat{};  // Speakers stand still in the room whichever way the head turns.
        std::memset(e.speakerMix.data(), 0, static_cast<std::size_t>(e.speakers) * B * sizeof(float));
    }

    for (std::uint32_t i = 0; i < e.desc.max_buses; ++i) {
        if (!e.buses[i].used) continue;
        std::memset(e.buses[i].left, 0, B * sizeof(float));
        std::memset(e.buses[i].right, 0, B * sizeof(float));
        const float product = i == 0 ? 1.0f : e.frameBuses[i].gain * e.busProduct[e.buses[i].parent];
        e.busProductFrom[i] = e.buses[i].primed ? e.busProduct[i] : product;
        e.busProduct[i] = product;
    }
    if (e.C) std::memset(e.shMix.data(), 0, static_cast<std::size_t>(e.C) * B * sizeof(float));

    if ((e.frame / B) % kRankInterval == 0) rankVoices(e);
    else {
        // A source that starts between rankings takes a free voice straight away.
        for (std::uint32_t i = 0; i < e.desc.max_sources; ++i)
            if (e.sources[i].state != RenderSource::State::Idle && !e.sources[i].primed && e.freeVoiceCount > 0) e.sources[i].wantDirect = true;
    }
    for (std::uint32_t i = 0; i < e.desc.max_beds; ++i) renderBed(e, i);
    std::uint32_t playing = 0, direct = 0, shared = 0;
    for (std::uint32_t i = 0; i < e.desc.max_sources; ++i) {
        renderSource(e, i);
        if (e.sources[i].state != RenderSource::State::Idle) {
            ++playing;
            if (e.sources[i].voice && e.sources[i].directMix > 0.0f) ++direct;
            else ++shared;
        }
    }
    decodeMix(e);
    e.previousDecoder = nullptr;
    if (e.retiringSet) {
        if (e.retired.push({Retired::Kind::Hrtf, e.retiringSet, nullptr})) e.retiringSet = nullptr;
    }
    if (e.retiringLayout && e.retired.push({Retired::Kind::Speakers, const_cast<SpeakerLayout*>(e.retiringLayout), nullptr})) e.retiringLayout = nullptr;
    const float masterTo = e.frameBuses[0].gain, masterFrom = e.buses[0].primed ? e.buses[0].gain : masterTo;
    mixBuses(e);

    RenderBus& master = e.buses[0];
    // The finished channels: the master's two for headphones, or the speakers, which take the master's gain here and its stereo content
    // as a phantom pair.
    float* finals[kMaxSpeakers];
    std::uint32_t F = 2;
    if (e.speakers) {
        F = e.speakers;
        for (std::uint32_t k = 0; k < F; ++k) {
            float* out = finals[k] = e.speakerMix.data() + static_cast<std::size_t>(k) * B;
            applyRamp(out, B, masterFrom, masterTo);
            const float gl = e.layout->stereoIn(0)[k], gr = e.layout->stereoIn(1)[k];
            if (gl != 0.0f) vDSP_vsma(master.left, 1, &gl, out, 1, out, 1, B);
            if (gr != 0.0f) vDSP_vsma(master.right, 1, &gr, out, 1, out, 1, B);
        }
        e.opReal += 3ull * F * B;
    } else {
        if (e.stages.speakers()) cancelCrosstalk(e, master.left, master.right);
        finals[0] = master.left;
        finals[1] = master.right;
    }
    // Virtual bass, on a finished pair only: harmonics of the band the speakers cannot play. Before the 2.1 split and the limiter.
    if (F == 2) {
        const bool on = e.stages.speakers() && e.virtualBassOn.load(std::memory_order_acquire);
        if (on) {
            if (!e.virtualBassRan) ms_virtual_bass_reset(e.virtualBass.get());
            ms_virtual_bass_process(e.virtualBass.get(), finals[0], finals[1], B);
            e.opReal += 40ull * B;
        }
        e.virtualBassRan = on;
    }
    const bool legacy = e.stages.target == MS_PROFILE_LEGACY;
    const auto splitSub = [&] {
        // 2.1: a third channel for the subwoofer, split from the finished pair.
        if (outCount == 3 && F == 2) {
            float* sub = finals[2] = e.subMix.data();
            if (e.bass && (legacy || e.stages.target == MS_PROFILE_DISCRETE_2_1)) {
                vDSP_vadd(finals[0], 1, finals[1], 1, sub, 1, B);
                for (auto& stage : e.bassLow) stage.process(sub, B);
                applyRamp(sub, B, e.bassGainFrom, e.bassGain);
                e.bassGainFrom = e.bassGain;
                for (std::uint32_t c = 0; c < 2; ++c)
                    for (auto& stage : e.bassHigh[c]) stage.process(finals[c], B);
                e.opReal += 12ull * B;
            } else {
                std::memset(sub, 0, B * sizeof(float));
            }
            F = 3;
        }
    };
    // Preserve the original ordering for engines without a configured target.
    if (!legacy) splitSub();
    // Headphone correction, on a finished pair only.
    if (F == 2 && e.stages.headphones()) {
        const uint32_t seq = e.outputEqSequence.load(std::memory_order_acquire);
        if (seq != e.outputEqSeen && (seq & 1u) == 0) {
            const mspatial::core::OutputEqDesign copy = e.outputEqPending;
            if (e.outputEqSequence.load(std::memory_order_acquire) == seq) {
                const bool fresh = !e.outputEq.on;
                e.outputEq = copy;
                e.outputEqSeen = seq;
                for (uint32_t c = 0; c < 2; ++c)
                    for (uint32_t i = 0; i < 16; ++i) {
                        e.outputEqState[c][i].setCoefficients(copy.stages[i]);
                        if (fresh) e.outputEqState[c][i].clear();
                    }
            }
        }
        if (e.outputEq.on) {
            for (uint32_t c = 0; c < 2; ++c) {
                for (uint32_t i = 0; i < e.outputEq.count; ++i) e.outputEqState[c][i].process(finals[c], B);
                if (e.outputEq.gain != 1.0f) vDSP_vsmul(finals[c], 1, &e.outputEq.gain, finals[c], 1, B);
            }
            e.opReal += 10ull * B * e.outputEq.count;
        }
    }
    if (e.stages.speakers() && F >= 2 && F <= 3) {
        for (uint32_t c = 0; c < (legacy ? 2u : F); ++c)
            e.speakerCorrection.processFilters(c, finals[c], B, e.opReal);
        if (!legacy)
            for (uint32_t c = 0; c < F; ++c) e.speakerCorrection.processDelayGain(c, finals[c], B, e.opReal);
    }
    if (e.stages.compensation)
        ms_loudness_comp_process(F == 3 && !e.fixedLayout ? e.quietSub.get() : e.quiet.get(), finals, B);
    // Output dynamics (linked compressor, loudness normalisation) and the BS.1770 meter, on every finished channel. Off, it only meters.
    if (e.dynamics) {
        ms_dynamics_process(e.dynamics.get(), finals, F, B);
        e.opReal += 12ull * F * B;
    }
    if (legacy) {
        splitSub();
        if (F <= 3)
            for (uint32_t c = 0; c < F; ++c) e.speakerCorrection.processDelayGain(c, finals[c], B, e.opReal);
    }
    if (e.desc.limiter) {
        float peak = 0.0f;
        for (std::uint32_t c = 0; c < F; ++c) {
            float channelPeak = 0.0f;
            vDSP_maxmgv(finals[c], 1, &channelPeak, B);
            peak = std::max(peak, channelPeak);
        }
        const float target = peak > 1.0f ? 1.0f / peak : 1.0f;
        const float next = target < e.limiterGain ? target : std::min(1.0f, e.limiterGain + 0.002f);
        const float low = -1.0f, high = 1.0f;
        for (std::uint32_t c = 0; c < F; ++c) {
            applyRamp(finals[c], B, e.limiterGain, next);
            vDSP_vclip(finals[c], 1, &low, &high, finals[c], 1, B);
        }
        e.limiterGain = next;
    }
    float sums[2] = {0, 0}, peaks[2] = {0, 0};
    bool finite = true;
    std::uint64_t overs = 0;
    for (std::uint32_t c = 0; c < F; ++c) {
        float sum = 0.0f, peak = 0.0f;
        vDSP_svesq(finals[c], 1, &sum, B);
        vDSP_maxmgv(finals[c], 1, &peak, B);
        finite = finite && std::isfinite(sum);
        if (c < 2) {
            sums[c] = sum;
            peaks[c] = peak;
        }
        if (peak > 1.0f)
            for (std::uint32_t t = 0; t < B; ++t) overs += std::fabs(finals[c][t]) > 1.0f;
    }
    if (!finite) {
        for (std::uint32_t c = 0; c < F; ++c) std::memset(finals[c], 0, B * sizeof(float));
        e.stats.faults.fetch_add(1, std::memory_order_relaxed);
        sums[0] = sums[1] = peaks[0] = peaks[1] = 0.0f;
        overs = 0;
    }
    if (F == 1) {
        sums[1] = sums[0];
        peaks[1] = peaks[0];
    }
    if (outCount == F) {
        for (std::uint32_t c = 0; c < F; ++c) std::memcpy(outs[c], finals[c], B * sizeof(float));
    } else {
        // A speaker render asked for as stereo (or 2.1, with a silent subwoofer): fold the speakers down.
        if (outCount == 3) std::memset(outs[2], 0, B * sizeof(float));
        for (std::uint32_t side = 0; side < 2; ++side) {
            std::memset(outs[side], 0, B * sizeof(float));
            for (std::uint32_t k = 0; k < F; ++k) {
                const float g = e.layout->stereoOut(side)[k];
                if (g != 0.0f) vDSP_vsma(finals[k], 1, &g, outs[side], 1, outs[side], 1, B);
            }
        }
    }
    e.frame += B;

    AtomicStats& st = e.stats;
    const auto relaxed = std::memory_order_relaxed;
    st.frames.store(e.frame, relaxed);
    st.blocks.fetch_add(1, relaxed);
    st.overs.fetch_add(overs, relaxed);
    st.playing.store(playing, relaxed);
    st.direct.store(direct, relaxed);
    st.ambisonic.store(shared, relaxed);
    for (int c = 0; c < 2; ++c) {
        st.peak[c].store(peaks[c], relaxed);
        st.rms[c].store(std::sqrt(sums[c] / static_cast<float>(B)), relaxed);
    }
    st.opBlocks.fetch_add(1, relaxed);
    st.forward.store(e.opForward, relaxed);
    st.inverse.store(e.opInverse, relaxed);
    st.spectrum.store(e.opSpectrum, relaxed);
    st.real.store(e.opReal, relaxed);
    st.updates.store(e.opUpdates, relaxed);
}

}  // namespace

namespace {

// Renders frames into outCount channels: whole blocks straight into the caller's memory, a partial one through the FIFO.
std::uint64_t renderFrames(ms_engine& e, float* const* outs, std::uint32_t outCount, std::uint32_t frames) {
    const std::uint64_t begin = mach_absolute_time();
    const std::uint32_t B = e.B;
    float* fifo[kMaxSpeakers];
    for (std::uint32_t c = 0; c < outCount; ++c) fifo[c] = e.fifo.data() + static_cast<std::size_t>(c) * B;
    if (e.fifoChannels != outCount) e.fifoRead = e.fifoFill;  // Left by the other entry point, in another channel count.
    e.fifoChannels = outCount;
    // Timing for the head latency: given by the output for this call, or now and one buffer of lead.
    if (e.timingSet) {
        e.callRender = e.timingRender;
        e.callEar = static_cast<double>(static_cast<std::int64_t>(e.timingOutput - e.timingRender)) * e.ticksToSeconds + e.timingLatencyFrames / e.rate;
        e.timingSet = false;
    } else {
        e.callRender = begin;
        e.callEar = frames / e.rate + e.fallbackLatency.load(std::memory_order_relaxed);
    }
    e.callFirstFrame = e.frame - (e.fifoFill - e.fifoRead);  // Frames rendered earlier and still waiting play first.
    float* at[kMaxSpeakers];
    std::uint32_t done = 0;
    while (done < frames) {
        if (e.fifoRead < e.fifoFill) {
            const std::uint32_t take = std::min(frames - done, e.fifoFill - e.fifoRead);
            for (std::uint32_t c = 0; c < outCount; ++c) std::memcpy(outs[c] + done, fifo[c] + e.fifoRead, take * sizeof(float));
            e.fifoRead += take;
            done += take;
        } else if (frames - done >= B) {
            for (std::uint32_t c = 0; c < outCount; ++c) at[c] = outs[c] + done;
            renderBlock(e, at, outCount);
            done += B;
        } else {
            renderBlock(e, fifo, outCount);
            e.fifoRead = 0;
            e.fifoFill = B;
        }
    }
    const double seconds = static_cast<double>(mach_absolute_time() - begin) * e.ticksToSeconds;
    e.stats.last.store(seconds, std::memory_order_relaxed);
    if (seconds > e.stats.max.load(std::memory_order_relaxed)) e.stats.max.store(seconds, std::memory_order_relaxed);
    return e.frame;
}

}  // namespace

extern "C" uint64_t ms_engine_render(ms_engine* engine, float* left, float* right, uint32_t frames) {
    float* outs[2] = {left, right};
    return renderFrames(*engine, outs, 2, frames);
}

extern "C" uint64_t ms_engine_render_speakers(ms_engine* engine, float* const* channels, uint32_t frames) {
    return renderFrames(*engine, channels, engine->speakers ? engine->speakers : 2, frames);
}

extern "C" uint64_t ms_engine_render_2_1(ms_engine* engine, float* left, float* right, float* sub, uint32_t frames) {
    float* outs[3] = {left, right, sub};
    return renderFrames(*engine, outs, 3, frames);
}

extern "C" uint32_t ms_engine_output_channels(const ms_engine* engine) { return engine->speakers ? engine->speakers : 2; }

extern "C" uint64_t ms_engine_render_interleaved(ms_engine* engine, float* stereo, uint32_t frames) {
    float left[1024], right[1024];
    uint64_t position = engine->frame;
    const bool timed = engine->timingSet;
    const std::uint64_t renderAt = engine->timingRender, outputAt = engine->timingOutput;
    const std::uint32_t latency = engine->timingLatencyFrames;
    for (std::uint32_t done = 0; done < frames;) {
        const std::uint32_t chunk = std::min<std::uint32_t>(frames - done, 1024);
        if (timed && done > 0)  // Later chunks of one timed call: the same render time, their own frames' output time.
            ms_engine_set_render_timing(engine, renderAt, outputAt + static_cast<std::uint64_t>(done / engine->rate / engine->ticksToSeconds), latency);
        position = ms_engine_render(engine, left, right, chunk);
        const DSPSplitComplex split{left, right};
        vDSP_ztoc(&split, 1, reinterpret_cast<DSPComplex*>(stereo + 2ull * done), 2, chunk);
        done += chunk;
    }
    return position;
}
