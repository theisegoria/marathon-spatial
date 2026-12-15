// SPDX-License-Identifier: Apache-2.0
// The engine's two halves and the boundary between them.
//
// Control side -> render side: one snapshot of all continuous state, published by a wait-free triple index, and one ring of
// structural commands. Render side -> control side: a ring of retired objects, so nothing is freed on the render side, and
// relaxed atomics for telemetry. All render memory is allocated at creation.
#pragma once
#include <os/lock.h>

#include <memory>
#include <vector>

#include "Ambisonics.hpp"
#include "Common.hpp"
#include "Dsp.hpp"
#include "AirAbsorption.hpp"
#include "Crosstalk.hpp"
#include "Fft.hpp"
#include "HeadLatency.hpp"
#include "Speakers.hpp"
#include "SpeakerCorrection.hpp"
#include "marathon_spatial/marathon_spatial_profile.h"
#include "marathon_spatial/marathon_spatial_dynamics.h"
#include "hrtf/HrtfSet.hpp"

namespace mspatial::core {

struct BufferObject {
    Aligned<float> data;  // Interleaved
    std::uint64_t frames{};
    std::uint32_t channels{};
};

// Allocated lazily on the control side, retained per source slot for engine life.
// Only the render thread changes delay/filter state after publication.
struct OctaveReflectionState {
    Aligned<float> history;
    Biquad low[7][2], high[7][2], allpass[21];
    std::uint32_t write{};
    struct Tap { float delay{}, gain[8]{}, encode[16]{}; bool active{}; } taps[MS_MAX_REFLECTION_TAPS];
};

struct SourceSnapshot {
    ms_source_params params;
    std::uint32_t reflectionCount;
    ms_reflection_tap reflections[MS_MAX_REFLECTION_TAPS];
    std::uint32_t octaveReflectionCount{};
    ms_reflection_tap_octave octaveReflections[MS_MAX_REFLECTION_TAPS]{};
    OctaveReflectionState* octaveReflectionState{};
};
struct BedSnapshot {
    Quat orientation;
    float gain;
    std::uint32_t headLocked;
    std::uint32_t bus;  // Index; 0 is the master.
};
struct BusSnapshot {
    float gain, highpass, lowpass;
};
struct OutputStages {
    const AirAbsorptionBank* airBank{};
    ms_output_profile_kind target{};
    std::uint32_t stereoBus{};
    bool floor{}, compensation{};
    bool headphones() const { return target == MS_PROFILE_LEGACY || target == MS_PROFILE_HEADPHONES; }
    bool speakers() const { return target != MS_PROFILE_HEADPHONES; }
};
struct ListenerSnapshot {
    Vec3 position, velocity, forward{0, 0, -1}, up{0, 1, 0};
};

enum class CommandType : std::uint32_t {
    SourceReset, SourceBuffer, SourceCallback, SourcePlay, SourceStop, SourceSeek,
    BedReset, BedBuffer, BedCallback, BedPlay, BedStop,
    BusProcessor, BlockCallback, BufferRetire, SetHrtf, SetCrosstalk, SetSpeakers, SetBass
};

struct Command {
    CommandType type;
    std::uint32_t index;
    std::uint32_t a;
    std::uint32_t b;
    std::uint64_t frame;
    double position;
    void* pointer;
    void* pointer2;
};

struct Retired {
    enum class Kind : std::uint32_t { Buffer, Hrtf, Crosstalk, Speakers } kind;
    void* pointer;
    void* pointer2;
};

// State of one convolved voice. Pooled: as many as max_hrtf_voices.
struct HrtfVoice {
    float* input;        // [2 B]
    float* fdlRe;        // [P][B]
    float* fdlIm;
    float* filterRe;     // [slot][ear][P][B]: the two most recent filters
    float* filterIm;
    float* delay[2];     // Each ear's line, written twice so a read window never wraps. [2 kDelayFrames]
    float* bands[3];     // Reflection delay lines, low, mid, high. [kReflectionFrames]
    std::uint32_t fdlHead;
    std::uint32_t current;      // Which of filterRe / filterIm holds the newest.
    std::uint32_t partitions[2];
    std::uint32_t delayWrite;
    std::uint32_t bandWrite;
    float delayNow[2];
    float delayTarget[2];
    Vec3 lastDirection[2];
    const hrtf::HrtfSet* lastSet;
    bool haveFilter;
    bool crossfade;
    Biquad near[2];
    float nearGain[2];
    Biquad splitLow, splitHigh;
    struct Tap {
        float delay;
        float gain[3];
        float encode[16];
        bool active;
    } taps[MS_MAX_REFLECTION_TAPS];
};

// Source extent: a wide source spreads part of itself over this many decorrelated virtual points, each a velvet-noise filter
// reading kExtentHistory frames back at most.
inline constexpr std::uint32_t kExtentPoints = 4;
inline constexpr std::uint32_t kExtentTaps = 16;
inline constexpr std::uint32_t kExtentHistory = 512;
inline constexpr float kExtentBlur = 0.5f;  // Each point is blurred to a cap this fraction of the source's half-width.

struct RenderSource {
    enum class State : std::uint32_t { Idle, Playing, Stopping, Tail } state;
    BufferObject* buffer;
    std::uint32_t channel;
    bool loop;
    ms_source_callback callback;
    void* user;
    double position;           // Frames into the content; negative before it starts.
    double seekTarget;
    std::uint64_t startFrame;  // Pending start while scheduled.
    bool scheduled;
    bool primed;
    Vec3 smoothed;
    Vec3 smoothedDirection;
    float gain;
    OctaveReflectionState* octaveReflections{};
    float dryGain;             // What the reflections hear: follows params.gain, and falls to zero on a stop.
    float rate;
    float pan[2];              // Last equal-power gains, MS_SPATIAL_PAN
    // Pull buffer for callback sources: older frames first, for the interpolator's history.
    float* pull;
    std::uint32_t pullFill;
    float pullFraction;
    bool pullEnded;
    bool contentEnded;
    std::uint32_t tailBlocks;
    enum Stage { HighPass, LowPass, EqLow, EqMid, EqHigh, Air1, Air2, Rear, StageCount };
    Biquad stages[StageCount];
    float stageValue[StageCount];
    AirAbsorptionState fullBandAir;
    HrtfVoice* voice;
    std::uint32_t voiceDrain;  // Blocks a demoted voice still rings out: filter tail, ear delay and reflection delay lines.
    float directMix;
    bool wantDirect;
    float score;
    float encode[kMaxChannels];
    float encodeWeight;
    float peak;
    float speakerGain[kMaxSpeakers];  // Last panning gains on a speaker layout.
    bool haveSpeakerGain;
    // Source extent: the gains and encodings of the last block, and the input history the decorrelators read.
    float* extentHistory;             // [kExtentHistory + B]: older frames first.
    float extentCentre;               // Gain on the point at the centre: 1 for a point source.
    float extentSpread;               // Gain on each spread point: 0 for a point source.
    float extentEncode[kExtentPoints][kMaxChannels];
};

struct RenderBed {
    enum class State : std::uint32_t { Idle, Playing, Stopping } state;
    BufferObject* buffer;
    ms_bed_callback callback;
    void* user;
    std::uint32_t order;
    bool loop;
    bool scheduled;
    bool haveRotation;
    bool haveGain;
    std::uint64_t startFrame;
    std::int64_t position;
    float gain;
    float rotation[kRotationCells];
};

struct RenderBus {
    float* left;
    float* right;
    float gain;
    Biquad highpass[2], lowpass[2];
    float highpassHz, lowpassHz;
    ms_bus_processor processor;
    void* user;
    std::uint32_t parent;
    bool used;
    bool primed;  // A new bus starts at its gain instead of gliding there.
};

inline constexpr float kAirShelfHz[2] = {4000.0f, 12000.0f};
inline constexpr std::uint32_t kDelayFrames = 1024;  // Fits the largest onset delay, a block and the interpolator.
inline constexpr std::uint32_t kReflectionFrames = 8192;
inline constexpr std::uint32_t kMaxFilterTaps = 512;

struct AtomicStats {
    std::atomic<std::uint64_t> frames{0}, blocks{0}, overs{0}, faults{0};
    std::atomic<std::uint32_t> playing{0}, direct{0}, ambisonic{0};
    std::atomic<float> peak[2]{}, rms[2]{};
    std::atomic<double> last{0.0}, max{0.0};
    std::atomic<std::uint64_t> forward{0}, inverse{0}, spectrum{0}, real{0}, updates{0}, opBlocks{0};
};

struct SourcePublished {
    std::atomic<std::uint32_t> playing{0}, direct{0};
    std::atomic<double> position{0.0};
    std::atomic<float> level{0.0f};
};

}  // namespace mspatial::core

namespace mspatial::core {
// The headphone correction as designed on the control side: up to 16 biquads and a preamp gain.
struct OutputEqDesign {
    Biquad stages[16];
    uint32_t count{};
    float gain{1.0f};
    bool on{};
};
}  // namespace mspatial::core

struct ms_engine {
    using Snapshotted = mspatial::core::TripleIndex;
    ms_engine_desc desc{};
    float rate{};
    double ticksToSeconds{};
    std::uint32_t B{}, C{}, maxPartitions{};
    float inverseScale{};
    float smoothing{};

    // Control side.
    os_unfair_lock lock = OS_UNFAIR_LOCK_INIT;
    struct Slot {
        bool alive{};
        std::uint16_t generation{1};
    };
    std::vector<Slot> sourceSlots, bedSlots, bufferSlots, busSlots;
    std::vector<std::unique_ptr<mspatial::core::BufferObject>> buffers, retiringBuffers;
    std::vector<mspatial::core::SourceSnapshot> workSources;
    std::vector<mspatial::core::BedSnapshot> workBeds;
    std::vector<mspatial::core::BusSnapshot> workBuses;
    mspatial::core::ListenerSnapshot workListener;
    mspatial::core::OutputStages workStages, snapStages[3], stages;
    std::atomic<ms_output_profile_kind> target{MS_PROFILE_LEGACY};
    // Created once on the control thread. Published through the same snapshot as the buses.
    std::unique_ptr<ms_virtualizer, decltype(&ms_virtualizer_release)> virtualizer{nullptr, ms_virtualizer_release};
    std::unique_ptr<ms_room_floor, decltype(&ms_room_floor_destroy)> floor{nullptr, ms_room_floor_destroy};
    using Compensation = std::unique_ptr<ms_loudness_comp, decltype(&ms_loudness_comp_destroy)>;
    Compensation quiet{nullptr, ms_loudness_comp_destroy}, quietSub{nullptr, ms_loudness_comp_destroy};
    std::vector<mspatial::core::Command> pending;
    std::size_t pendingHead{};
    mspatial::hrtf::HrtfSet* currentSet{};
    std::shared_ptr<const mspatial::core::AmbisonicDecoder> currentDecoder;
    struct Held {
        mspatial::hrtf::HrtfSet* set;
        std::shared_ptr<const mspatial::core::AmbisonicDecoder> decoder;
    };
    std::vector<Held> heldSets;
    std::uint32_t highestSource{};
    std::vector<std::unique_ptr<mspatial::core::CrosstalkFilter>> heldCrosstalk;  // Freed when the render side retires them.
    const mspatial::core::CrosstalkFilter* currentCrosstalk{};
    // The parameters of the canceller in use, so a new HRTF set re-designs it on the new head. Control side.
    bool crosstalkKnown{};
    ms_crosstalk_params crosstalkParams{};
    std::uint64_t crosstalkMeasured{};  // The measured time of the position crosstalkParams follows, kept for a re-design.
    mspatial::core::SpeakerPlant crosstalkSpeakers{};  // Calibrated speaker paths the canceller is designed on (off: ideal speakers).
    std::vector<std::unique_ptr<mspatial::core::SpeakerLayout>> heldLayouts;  // Freed when the render side retires them.
    const mspatial::core::SpeakerLayout* currentLayout{};

    // The boundary.
    mspatial::core::TripleIndex triple;
    mspatial::core::Aligned<mspatial::core::SourceSnapshot> snapSources[3];
    mspatial::core::Aligned<mspatial::core::BedSnapshot> snapBeds[3];
    mspatial::core::Aligned<mspatial::core::BusSnapshot> snapBuses[3];
    mspatial::core::ListenerSnapshot snapListener[3];
    mspatial::core::SpscRing<mspatial::core::Command> commands;
    mspatial::core::SpscRing<mspatial::core::Retired> retired;
    // Head orientation with its sensor time (HeadLatency.hpp): written by any control thread, read once per block without a lock.
    mspatial::core::HeadPoseChannel headPose;
    mspatial::core::HeadPredictionSettings prediction;
    mspatial::core::HeadLatencyStats headLatency, cancellerLatency;
    std::atomic<float> fallbackLatency{0.0f};  // Seconds after the buffer, for render calls without timing.
    mspatial::core::AtomicStats stats;
    mspatial::core::Aligned<mspatial::core::SourcePublished> published;

    // Render side.
    mspatial::core::RealFft fft;
    mspatial::core::ShRotation rotation;
    std::uint64_t frame{};
    mspatial::core::Aligned<mspatial::core::RenderSource> sources;
    mspatial::core::Aligned<mspatial::core::RenderBed> beds;
    mspatial::core::Aligned<mspatial::core::RenderBus> buses;
    mspatial::core::Aligned<mspatial::core::HrtfVoice> voices;
    mspatial::core::Aligned<std::uint32_t> freeVoices;
    std::uint32_t freeVoiceCount{};
    std::vector<std::unique_ptr<mspatial::core::OctaveReflectionState>> octaveReflectionMemory;
    mspatial::core::Aligned<float> extentMemory;
    mspatial::core::Aligned<float> voiceMemory, pullMemory, busMemory, scratch, shMix, shInput, shFdlRe, shFdlIm;
    mspatial::core::Aligned<float> crossfadeRamp;
    mspatial::core::Aligned<std::uint32_t> ranking;
    std::uint32_t shFdlHead{};
    std::uint32_t shActiveBlocks{};
    const mspatial::hrtf::HrtfSet* set{};
    const mspatial::core::AmbisonicDecoder* decoder{};
    const mspatial::core::AmbisonicDecoder* previousDecoder{};
    mspatial::hrtf::HrtfSet* retiringSet{};
    mspatial::core::Aligned<float> fifo;
    std::uint32_t fifoRead{}, fifoFill{}, fifoChannels{2};
    // Speakers: 0 for headphones. The mix holds one channel per speaker, past the buses, before the master's gain.
    std::uint32_t speakers{};
    // The layout in use, or none. A layout given at creation is fixed; a headphone engine may switch to a two-speaker layout and back at
    // run time (ms_engine_set_speaker_layout), which leaves its output two channels either way.
    const mspatial::core::SpeakerLayout* layout{};
    const mspatial::core::SpeakerLayout* retiringLayout{};
    bool fixedLayout{};
    mspatial::core::Aligned<float> speakerMix;
    // Crosstalk cancellation on the stereo master: the filter in use, the one it replaces during this block's crossfade, and the history of
    // the sum and difference channels, which keeps running once a filter has ever been set so a later one starts with a full window.
    const mspatial::core::CrosstalkFilter* crosstalk{};
    const mspatial::core::CrosstalkFilter* previousCrosstalk{};
    const mspatial::core::CrosstalkFilter* retiringCrosstalk{};
    bool crosstalkFade{}, crosstalkFed{};
    std::uint32_t crosstalkHead{}, crosstalkPartitions{};
    // A crossfade over several blocks (CrosstalkFilter::fadeBlocks): blocks done of the total, and a filter (or off) that arrived during
    // it, waiting for it to finish.
    std::uint32_t crosstalkFadeDone{}, crosstalkFadeTotal{1};
    const mspatial::core::CrosstalkFilter* pendingCrosstalk{};
    bool crosstalkPending{};
    mspatial::core::Aligned<float> crosstalkWindow, crosstalkFdlRe, crosstalkFdlIm, crosstalkOut;
    // Bass management (2.1): fourth-order Linkwitz-Riley, each half two Butterworth stages. Render side; bassSet is the control side's.
    bool bass{}, bassSet{};
    float bassHz{}, bassGain{1.0f}, bassGainFrom{1.0f};
    mspatial::core::Biquad bassHigh[2][2], bassLow[2];
    // Virtual bass on the finished pair, for speakers too small for the low band. Made with the engine; the flag is the control
    // side's, and the render side clears the filters when it first sees it on.
    struct VirtualBassDeleter { void operator()(ms_virtual_bass* b) const noexcept { ms_virtual_bass_destroy(b); } };
    std::unique_ptr<ms_virtual_bass, VirtualBassDeleter> virtualBass;
    std::atomic<bool> virtualBassOn{false};
    bool virtualBassRan{};
    // Output dynamics and the loudness meter on the finished channels (Dynamics.cpp). Made with the engine; off until set.
    struct DynamicsDeleter { void operator()(ms_dynamics* d) const noexcept { ms_dynamics_destroy(d); } };
    std::unique_ptr<ms_dynamics, DynamicsDeleter> dynamics;
    // Headphone correction: designed on the control side under a sequence lock, copied by the render side between blocks.
    std::atomic<uint32_t> outputEqSequence{0};
    mspatial::core::OutputEqDesign outputEqPending;
    uint32_t outputEqSeen{0};
    mspatial::core::OutputEqDesign outputEq;
    mspatial::core::Biquad outputEqState[2][16];
    mspatial::core::SpeakerCorrectionStage speakerCorrection;  // Per-speaker calibration (SpeakerCal.cpp); off until set.
    mspatial::core::Aligned<float> subMix;
    float limiterGain{1.0f};
    float airTable[2]{};   // Shelf gains in dB per metre
    std::unique_ptr<mspatial::core::AirAbsorptionBank> fullBandAirBank; // Immutable, retained to engine destruction.
    std::uint64_t opForward{}, opInverse{}, opSpectrum{}, opReal{}, opUpdates{};
    mspatial::core::Quat headFrom;
    // Head latency, render side: the last pose read, the timing given for the next render call, and the current call's timing:
    // its host time, the frame the caller's buffer starts at, and seconds from the call to that frame reaching the ear.
    mspatial::core::HeadPoseSample lastPose;
    std::uint64_t timingRender{}, timingOutput{};
    std::uint32_t timingLatencyFrames{};
    bool timingSet{};
    std::uint64_t callRender{}, callFirstFrame{};
    double callEar{};
    mspatial::core::Vec3 right{1, 0, 0}, up{0, 1, 0}, back{0, 0, 1};
    const mspatial::core::ListenerSnapshot* listener{};
    const mspatial::core::SourceSnapshot* frameSources{};
    const mspatial::core::BedSnapshot* frameBeds{};
    const mspatial::core::BusSnapshot* frameBuses{};
    // Gain from a bus's content to the master's input, leaving out the master's own gain: content that joins the master
    // directly (the ambisonic decode) goes through that gain once there. busProductFrom is the previous block's value.
    float busProduct[256]{};
    float busProductFrom[256]{};
    ms_block_callback blockCallback{};
    void* blockUser{};
};
