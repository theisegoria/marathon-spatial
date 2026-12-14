#pragma once
// Material DSP: a recorded sound shaped by what is happening to the material that made it.
//
// One recording per material class cannot sound like every size, speed and state. A MaterialVoice plays a recorded one-shot
// through a per-voice chain whose settings come from the event's physical state, fixed when the voice starts:
//   1. size and stiffness: band-limited resampling (Smith's windowed-sinc interpolation) by the ratio of the struck object's
//      lowest excited mode to the recording's measured fundamental, times sqrt(tension / reference) for a line under load;
//   2. impact speed and hardness: a high shelf of the Hertz contact time against the recording's reference contact time, and a
//      transient lift for a shorter contact;
//   3. a hybrid tail: the recording's first milliseconds, then an equal-power crossfade into a bank of the object's own modes
//      (two-pole resonators, the same recursion as ModalSynth), level-matched to the recording at the crossfade;
//   4. state: damage and looseness add damping, a clapping-crack asymmetry and buzz; liquid and foam add damping and a high cut;
//      contents damp the shell; a hot metal ticks as it cools.
// A MaterialContactLoop plays a scrape or roll loop as grains whose rate and pitch follow slip speed, whose gain follows normal
// force and whose spread and brightness follow surface roughness; rolling adds the body's rotation as a modulation.
//
// Determinism: settings are computed from authoritative event state (materialVoiceParams), every random choice comes from the
// event's seed, and arithmetic is fixed-order double: the same start and the same render calls give the same bits. Nothing here
// opens an audio device. Constructors allocate; start, set, render and stop do not.
//
// Every mapping constant marked [presentation] is an uncalibrated default for the owner's listening pass, not a measured fact.
#include "marathon_spatial/physics/AudioAsset.hpp"
#include "marathon_spatial/physics/Modal.hpp"
#include "marathon_spatial/physics/Source.hpp"
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace mspatial::physics {
// ---- Cook-time measurement ---------------------------------------------------------------------------------------------
// What a recording is, measured once (script/audio_cook_provisional.py measure-dsp writes the same fields to the manifest).
struct RecordingAnalysis {
    // Lowest spectral peak within 20 dB of the strongest (30 Hz..16 kHz) whose prominence reaches MinimumFundamentalConfidenceDb;
    // with none, the most prominent such peak (then untrusted). 0 when there is no peak.
    double fundamentalHz{};
    double confidenceDb{};   // its prominence: over the median of the third octave around it, its main lobe excluded
    double centroidHz{};     // spectral centroid of the analysed window
    double onsetSeconds{};   // first sample above 1 % of the peak
    double attackSeconds{};  // onset to the envelope peak
    double decay60Seconds{}; // -60 dB time of a log-linear fit to the envelope after the peak (0 when under 20 dB of range)
};
// The window is the onset plus at most 1 s, Hann, zero-padded to 2^16; the peak is then refined by a golden-section search of
// the windowed signal's DTFT magnitude, so a clean partial is measured to well under a cent.
[[nodiscard]] RecordingAnalysis analyzeRecording(std::span<const float> mono,double sampleRateHz);
[[nodiscard]] double spectralCentroidHz(std::span<const float> mono,double sampleRateHz);
// Power per bin (0..N/2) of the Hann-windowed buffer zero-padded to a power of two of at least minimumLength (vDSP real DFT).
struct PowerSpectrum {std::vector<double> power;double binHz{};};
[[nodiscard]] PowerSpectrum powerSpectrum(std::span<const float> mono,double sampleRateHz,std::size_t minimumLength=4096);
// Energy share above a frequency (0..1), Hann-windowed DFT of the whole buffer.
[[nodiscard]] double energyAboveHz(std::span<const float> mono,double sampleRateHz,double frequencyHz);
// The frequency in [guess - halfWidth, guess + halfWidth] maximising |DTFT| of the Hann-windowed buffer.
[[nodiscard]] double refinePeakHz(std::span<const float> mono,double sampleRateHz,double guessHz,double halfWidthHz);
// Below this confidence a fundamental is not trusted for re-pitching (noise-like recordings: concrete thuds, fabric).
inline constexpr double MinimumFundamentalConfidenceDb=12;

// ---- Event state to voice settings -------------------------------------------------------------------------------------
// The physical state of one event, from authoritative simulation state and the resolved material record.
struct MaterialEventState {
    double recordingFundamentalHz{},recordingConfidenceDb{}; // RecordingAnalysis of the recording that plays
    double objectLowestModeHz{};      // lowest mode the contact excites on the struck object (lowestExcitedModeHz); 0 unknown
    double impactSpeedMPerS{};        // closing speed; 0 unknown
    double referenceSpeedMPerS{1};    // the recording's: its strength band (contactSoundReferenceSpeed)
    double contactSeconds{};          // Hertz duration of this contact; 0 unknown
    double tensionN{},referenceTensionN{}; // a line under load (Cosserat): pitch follows sqrt(tension / reference)
    double damage{};                  // 0..1 cracked or failed share of the struck element
    double wetness{};                 // 0..1 liquid film coverage (water, oil, blood)
    double foam{};                    // 0..1 foam coverage
    double fill{};                    // 0..1 contents of a hollow body
    double temperatureK{},ambientK{293.15};
    bool thermalTicks{};              // the material ticks as it cools (metals)
    double looseness{};               // 0..1 derelict condition: loose fixings rattle
    std::uint64_t seed{1};
};
struct MaterialVoiceParams {
    double pitchRatio{1};             // playback rate multiplier, [1/4, 4]
    double tailFrequencyScale{1};     // multiplies every tail mode: sqrt(tension / reference) for a loaded line
    double tiltDb{};                  // high shelf gain, [-12, 12]
    double tiltCornerHz{2000};
    double transientGain{1};          // lift of the first milliseconds, [0.7, 1.6]
    double attackSeconds{.03};        // recording kept before the tail crossfade
    double crossfadeSeconds{.02};
    double tailMix{};                 // 0: recording only; 1: the modal tail replaces it after the attack
    double tailGain{1};               // contents: a filled shell rings less
    double dampingScale{1};           // multiplies every tail mode's damping ratio
    double extraDecayPerSecond{};     // added exponential decay of the recording part
    double highCutHz{};               // 0: none
    double rattle{};                  // 0..1 clapping asymmetry and buzz
    double thermalTicksPerSecond{};
    double gain{1};
    std::uint64_t seed{1};
};
[[nodiscard]] MaterialVoiceParams materialVoiceParams(const MaterialEventState&);
// Hertz: contact duration scales as v^(-1/5) at fixed masses, radius and moduli (K. L. Johnson, Contact Mechanics, 1985,
// section 11.4, eq. 11.24), so tau / tau_ref = (v_ref / v)^(1/5).
[[nodiscard]] double hertzDurationRatio(double speedMPerS,double referenceSpeedMPerS) noexcept;
// The reference closing speed of a recording's strength band: light, medium, heavy are below 0.5, 0.5 to 2, above 2 m/s
// (contactSoundStrength); their geometric centres 0.35, 1 and 2.8 m/s [presentation].
[[nodiscard]] double contactSoundReferenceSpeed(int strength) noexcept;

// One mode of the tail: frequency, damping ratio and starting amplitude (any consistent unit; the voice level-matches the tail).
struct MaterialTailMode {double frequencyHz{},dampingRatio{},amplitude{};};
// The struck object's modes as one contact excites them: A_k = g[s][k] P(omega_k, tau) / omega_d,k (ModalSynth's excitation).
// Writes at most out.size() strongest modes in ascending frequency and returns the count.
std::size_t materialTailFromModel(const ModalModel&,std::uint32_t sample,double contactSeconds,std::span<MaterialTailMode> out);
// Lowest mode whose |gain| at the sample is at least `share` of the largest there: what a strike at that point sounds as.
[[nodiscard]] double lowestExcitedModeHz(const ModalModel&,std::uint32_t sample,double share=.1);

// ---- The one-shot voice ------------------------------------------------------------------------------------------------
struct MaterialVoiceSettings {
    static constexpr std::uint32_t MaximumTailModes=64;
    double sampleRateHz{48000};
    std::uint32_t maximumTailModes{32};
    double cullLevel{1e-5};           // tail envelope, relative to the recording's peak, under which the voice ends
};
class MaterialVoice final : public BlockSource {
public:
    explicit MaterialVoice(const MaterialVoiceSettings& settings={});
    ~MaterialVoice() override;
    MaterialVoice(MaterialVoice&&) noexcept;
    MaterialVoice& operator=(MaterialVoice&&) noexcept;
    // Starts at the next rendered frame. tail may be empty (no modal tail). Modes over the voice's capacity or above 0.45 fs are
    // dropped. An empty or null sample makes a finished voice.
    void start(std::shared_ptr<const MonoSample> sample,const MaterialVoiceParams& params,std::span<const MaterialTailMode> tail) noexcept;
    void render(std::span<float> mono) noexcept override;
    [[nodiscard]] bool finished() const noexcept override;
    void stop() noexcept;
    struct Stats {std::uint64_t framesRendered{},buzzTicks{},thermalTicks{};std::uint32_t tailModes{};double tailScale{};};
    [[nodiscard]] const Stats& stats() const noexcept;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// ---- Continuous contacts -----------------------------------------------------------------------------------------------
struct MaterialContactSettings {
    double sampleRateHz{48000};
    std::uint32_t maximumGrains{48};
    std::uint64_t seed{1};
    double grainSeconds{.04};
    double grainSpacingM{.01};        // slip per grain: grain rate = slip / spacing, [2, 600] /s [presentation]
    double referenceSpeedMPerS{1};    // the loop's own slip speed: pitch 1 there
    double referenceForceN{50};       // the loop's own normal force: gain 1 there
    double pitchExponent{.5};         // pitch = (slip / reference)^exponent, [0.5, 2] [presentation]
};
struct MaterialContactState {
    double slipSpeedMPerS{};          // sliding speed, or the rolling speed of the contact point
    double normalForceN{};
    double roughness{.5};             // 0 polished .. 1 rough: grain spread and brightness
    bool rolling{};
    double angularRateHz{};           // rolling: revolutions per second of the body
    double outOfRound{.15};           // rolling: modulation depth of one revolution [presentation]
    double wetness{};                 // 0..1: a high cut, as on the one-shot voice
};
[[nodiscard]] double contactGrainRateHz(const MaterialContactState&,const MaterialContactSettings&) noexcept;
[[nodiscard]] double contactPitch(const MaterialContactState&,const MaterialContactSettings&) noexcept;
[[nodiscard]] double contactGain(const MaterialContactState&,const MaterialContactSettings&) noexcept;
class MaterialContactLoop final : public BlockSource {
public:
    MaterialContactLoop(std::shared_ptr<const MonoSample> loop,const MaterialContactSettings& settings);
    ~MaterialContactLoop() override;
    MaterialContactLoop(MaterialContactLoop&&) noexcept;
    MaterialContactLoop& operator=(MaterialContactLoop&&) noexcept;
    // Applies from the next rendered frame; rate, pitch and gain glide over 20 ms. Zero slip or force fades the loop out.
    void set(const MaterialContactState& state) noexcept;
    void render(std::span<float> mono) noexcept override;
    [[nodiscard]] bool finished() const noexcept override {return false;}
    struct Stats {std::uint64_t grainsStarted{},grainsRefused{};};
    [[nodiscard]] const Stats& stats() const noexcept;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
