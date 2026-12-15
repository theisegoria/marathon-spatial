// SPDX-License-Identifier: Apache-2.0
#include "Crosstalk.hpp"

#include <algorithm>
#include <array>
#include <cmath>

#include "Fft.hpp"
#include "hrtf/HrtfSet.hpp"
#include <unordered_map>

namespace mspatial::core {
namespace {

constexpr double kPiD = 3.14159265358979323846;
using Complex = std::complex<double>;
using Matrix = std::array<std::array<Complex, 2>, 2>;

// Brown and Duda's head shadow at the ear for a source theta radians off that ear's axis.
Complex shadow(double omega, double theta, double radius, double c) {
    constexpr double alphaMin = 0.1, thetaMin = 150.0 * kPiD / 180.0;
    const double alpha = (1.0 + alphaMin / 2.0) + (1.0 - alphaMin / 2.0) * std::cos(theta / thetaMin * kPiD);
    const double w0 = c / radius;
    return Complex(1.0, alpha * omega / (2.0 * w0)) / Complex(1.0, omega / (2.0 * w0));
}

// Woodworth's delay at the ear relative to the head's centre: shorter for an ear facing the source, round the sphere for one that is not.
double earDelay(double theta, double radius, double c) {
    return theta < kPiD / 2.0 ? -radius / c * std::cos(theta) : radius / c * (theta - kPiD / 2.0);
}

// 1 inside [low, high], falling to 0 over an octave either side along a raised cosine.
double bandWeight(double hz, double low, double high) {
    const auto edge = [](double octaves) { return octaves >= 1.0 ? 0.0 : 0.5 * (1.0 + std::cos(kPiD * octaves)); };
    if (hz <= 0.0) return 0.0;
    if (hz < low) return edge(std::log2(low / hz));
    if (hz > high) return edge(std::log2(hz / high));
    return 1.0;
}

struct Head {
    double x, z, yaw;  // Metres right and back of the centre, and radians turned to the left.
    double y = 0.0;    // Metres above the speakers' height.
};

bool hasDesk(const ms_crosstalk_params& p) { return p.desk_height_m > 0.0f && p.desk_reflection > 0.0f; }

// What the plant hears from a speaker: the speaker itself and, over a desk, its mirror image in the desk below, each as the vector from
// the head's centre, its length and a gain (the desk's reflection coefficient for the image). Returns how many.
struct Path {
    double ux, uy, uz, r, gain;
};
int speakerPaths(const ms_crosstalk_params& p, const Head& head, int speaker, Path out[2]) {
    const double span = p.speaker_span_degrees * kPiD / 180.0, D = p.listener_distance_m;
    const double speakerX[2] = {-D * std::sin(span), D * std::sin(span)}, speakerZ = -D * std::cos(span);
    const double ux = speakerX[speaker] - head.x, uz = speakerZ - head.z, uy = 0.0 - head.y;
    out[0] = {ux, uy, uz, uy == 0.0 ? std::hypot(ux, uz) : std::hypot(ux, uy, uz), 1.0};
    if (!hasDesk(p)) return 1;
    const double below = -2.0 * p.desk_height_m - head.y;
    out[1] = {ux, below, uz, std::hypot(ux, below, uz), static_cast<double>(p.desk_reflection)};
    return 2;
}

// The plant before normalisation: [ear][speaker], with the speakers at distance and span and the head where it is. The sphere's cues
// depend only on the angle from each ear's axis, so a head above or below the speakers, or a desk image below them, is geometry alone.
Matrix rawPlant(const ms_crosstalk_params& p, const Head& head, double hz, double c) {
    const double a = p.head_radius_m, D = p.listener_distance_m, omega = 2.0 * kPiD * hz;
    // Facing -Z turned by yaw towards -X; the right ear's axis is the head's right.
    const double rightX = std::cos(head.yaw), rightZ = -std::sin(head.yaw);
    Matrix h{};
    for (int speaker = 0; speaker < 2; ++speaker) {
        Path paths[2];
        const int count = speakerPaths(p, head, speaker, paths);
        for (int ear = 0; ear < 2; ++ear) {
            const double side = ear == 0 ? -1.0 : 1.0;
            for (int i = 0; i < count; ++i) {
                const Path& u = paths[i];
                const double theta = std::acos(std::clamp(side * (u.ux * rightX + u.uz * rightZ) / u.r, -1.0, 1.0));
                const Complex v = D / u.r * shadow(omega, theta, a, c) * std::polar(1.0, -omega * (u.r / c + earDelay(theta, a, c)));
                h[ear][speaker] = i == 0 ? v : h[ear][speaker] + u.gain * v;
            }
        }
    }
    return h;
}

// The plant from a measured set on a frequency grid of N points: each filter's spectrum is taken once, by FFT, and kept. A head's
// directions are looked up once (prepare), then read at every bin (at).
class MeasuredPlant {
public:
    struct Prepared {
        int count[2]{};
        hrtf::Neighbours n[2][2]{};  // [speaker][path]
        double r[2][2]{}, gain[2][2]{}, delay[2][2][2]{};  // delay: [speaker][path][ear], in samples
    };
    MeasuredPlant(const hrtf::HrtfSet& set, std::uint32_t N) : set_(set), N_(N), fft_(N), time_(N), re_(N / 2), im_(N / 2) {}
    Prepared prepare(const ms_crosstalk_params& p, const Head& head) const {
        Prepared out;
        const double rightX = std::cos(head.yaw), rightZ = -std::sin(head.yaw);   // the head's right
        const double frontX = -std::sin(head.yaw), frontZ = -std::cos(head.yaw);  // and where it faces
        for (int speaker = 0; speaker < 2; ++speaker) {
            Path paths[2];
            out.count[speaker] = speakerPaths(p, head, speaker, paths);
            for (int i = 0; i < out.count[speaker]; ++i) {
                const Path& u = paths[i];
                // The direction in the head's frame: +x right, +y up, -z ahead, as the set's directions are.
                const Vec3 local(static_cast<float>((u.ux * rightX + u.uz * rightZ) / u.r), static_cast<float>(u.uy / u.r),
                                 static_cast<float>(-(u.ux * frontX + u.uz * frontZ) / u.r));
                hrtf::Neighbours& n = out.n[speaker][i];
                set_.query(local, n);
                out.r[speaker][i] = u.r;
                out.gain[speaker][i] = u.gain;
                for (int ear = 0; ear < 2; ++ear) {
                    double delay = 0.0;
                    for (int j = 0; j < 4; ++j)
                        if (n.weight[j] > 0.0f) delay += static_cast<double>(n.weight[j]) * set_.delays[static_cast<std::size_t>(n.index[j]) * 2 + ear];
                    out.delay[speaker][i][ear] = delay;
                }
            }
        }
        return out;
    }
    // [ear][speaker] at grid bin k, before normalisation, for a prepared head.
    Matrix at(const ms_crosstalk_params& p, const Prepared& head, std::uint32_t k, double c) {
        const double D = p.listener_distance_m;
        const double omega = 2.0 * kPiD * k * set_.sampleRate / N_;
        Matrix h{};
        for (int speaker = 0; speaker < 2; ++speaker)
            for (int i = 0; i < head.count[speaker]; ++i) {
                const hrtf::Neighbours& n = head.n[speaker][i];
                const double r = head.r[speaker][i];
                for (int ear = 0; ear < 2; ++ear) {
                    Complex sum{};
                    for (int j = 0; j < 4; ++j) {
                        if (n.weight[j] <= 0.0f) continue;
                        sum += static_cast<double>(n.weight[j]) * spectrum(n.index[j], ear)[k];
                    }
                    const Complex v = D / r * sum * std::polar(1.0, -omega * (r / c + head.delay[speaker][i][ear] / set_.sampleRate));
                    h[ear][speaker] = i == 0 ? v : h[ear][speaker] + head.gain[speaker][i] * v;
                }
            }
        return h;
    }
    Matrix at(const ms_crosstalk_params& p, const Head& head, std::uint32_t k, double c) { return at(p, prepare(p, head), k, c); }

private:
    const std::vector<Complex>& spectrum(std::uint32_t direction, int ear) {
        const std::uint64_t key = static_cast<std::uint64_t>(direction) * 2 + static_cast<std::uint64_t>(ear);
        auto found = cache_.find(key);
        if (found != cache_.end()) return found->second;
        std::fill(time_.begin(), time_.end(), 0.0f);
        const float* taps = set_.filters.data() + key * set_.taps;
        std::copy(taps, taps + std::min(set_.taps, N_), time_.begin());
        fft_.forward(time_.data(), re_.data(), im_.data());
        const std::uint32_t bins = N_ / 2;
        std::vector<Complex> s(bins + 1);
        s[0] = 0.5 * re_[0];
        s[bins] = 0.5 * im_[0];
        for (std::uint32_t b = 1; b < bins; ++b) s[b] = Complex(0.5 * re_[b], 0.5 * im_[b]);
        return cache_.emplace(key, std::move(s)).first->second;
    }
    const hrtf::HrtfSet& set_;
    std::uint32_t N_;
    RealFft fft_;
    std::vector<float> time_, re_, im_;
    std::unordered_map<std::uint64_t, std::vector<Complex>> cache_;
};

Matrix multiply(const Matrix& a, const Matrix& b) {
    Matrix out{};
    for (int i = 0; i < 2; ++i)
        for (int j = 0; j < 2; ++j) out[i][j] = a[i][0] * b[0][j] + a[i][1] * b[1][j];
    return out;
}

Matrix adjoint(const Matrix& a) { return {{{std::conj(a[0][0]), std::conj(a[1][0])}, {std::conj(a[0][1]), std::conj(a[1][1])}}}; }

Matrix inverse(const Matrix& a) {
    const Complex det = a[0][0] * a[1][1] - a[0][1] * a[1][0];
    return {{{a[1][1] / det, -a[0][1] / det}, {-a[1][0] / det, a[0][0] / det}}};
}

bool valid(const ms_crosstalk_params& p) {
    if (!(p.speaker_span_degrees >= 2.0f && p.speaker_span_degrees <= 60.0f) || !(p.head_radius_m >= 0.05f && p.head_radius_m <= 0.15f)) return false;
    if (!(p.max_boost_db >= 3.0f && p.max_boost_db <= 30.0f) || !(p.edge_boost_db >= 3.0f && p.edge_boost_db <= p.max_boost_db)) return false;
    if (!(p.low_hz >= 20.0f) || !(p.high_hz > p.low_hz * 2.0f) || !(p.listener_distance_m >= 0.2f && p.listener_distance_m <= 5.0f)) return false;
    if (!(std::fabs(p.head_x_m) <= 0.5f) || !(std::fabs(p.head_z_m) <= 0.5f) || !(std::fabs(p.head_yaw_degrees) <= 60.0f)) return false;
    if (!(p.robust_radius_m >= 0.0f && p.robust_radius_m <= 0.1f)) return false;
    if (!(p.robust_yaw_degrees >= 0.0f && p.robust_yaw_degrees <= 20.0f) || !(p.robust_height_m >= 0.0f && p.robust_height_m <= 0.1f)) return false;
    if (!(p.desk_height_m == 0.0f || (p.desk_height_m >= 0.02f && p.desk_height_m <= 0.5f)) || !(p.desk_reflection >= 0.0f && p.desk_reflection <= 0.95f)) return false;
    if (p.crossfade_blocks > 64) return false;
    // The head, wherever the design puts it, stays clear of both speakers.
    const double span = p.speaker_span_degrees * kPiD / 180.0, D = p.listener_distance_m;
    for (double sx : {-D * std::sin(span), D * std::sin(span)})
        if (std::hypot(sx - p.head_x_m, -D * std::cos(span) - p.head_z_m) < p.head_radius_m + p.robust_radius_m + 0.05) return false;
    return true;
}

}  // namespace

void crosstalkPlant(const ms_crosstalk_params& p, double hz, double c, Complex out[2][2]) {
    const Matrix h = rawPlant(p, {p.head_x_m, p.head_z_m, p.head_yaw_degrees * kPiD / 180.0}, hz, c);
    const Complex reference = rawPlant(p, {0.0, 0.0, 0.0}, hz, c)[0][0];
    for (int i = 0; i < 2; ++i)
        for (int j = 0; j < 2; ++j) out[i][j] = h[i][j] / reference;
}

void crosstalkPlantMeasured(const ms_crosstalk_params& p, const hrtf::HrtfSet& set, double hz, double c, Complex out[2][2]) {
    // On a fine grid, at the bin nearest hz.
    constexpr std::uint32_t N = 1u << 14;
    MeasuredPlant plant(set, N);
    const auto k = static_cast<std::uint32_t>(std::clamp(std::lround(hz * N / set.sampleRate), 0L, static_cast<long>(N / 2)));
    const Matrix h = plant.at(p, Head{p.head_x_m, p.head_z_m, p.head_yaw_degrees * kPiD / 180.0}, k, c);
    const Complex reference = plant.at(p, Head{0.0, 0.0, 0.0}, k, c)[0][0];
    for (int i = 0; i < 2; ++i)
        for (int j = 0; j < 2; ++j) out[i][j] = h[i][j] / reference;
}

Complex speakerPlantFactor(const SpeakerPlant& plant, int speaker, double hz) {
    if (!plant.on || !(hz > 0.0)) return 1.0;
    const double x = std::clamp(12.0 * std::log2(hz / 20.0), 0.0, static_cast<double>(kSpeakerPlantGrid - 1));
    const auto i = std::min(static_cast<std::uint32_t>(x), kSpeakerPlantGrid - 2);
    const double t = x - i, db = (1.0 - t) * plant.magnitudeDb[speaker][i] + t * plant.magnitudeDb[speaker][i + 1];
    return std::polar(std::pow(10.0, std::clamp(db, -6.0, 6.0) / 20.0), -2.0 * kPiD * hz * plant.delaySeconds[speaker]);
}

std::unique_ptr<CrosstalkFilter> designCrosstalk(const ms_crosstalk_params& p, float rate, std::uint32_t B, double c, const hrtf::HrtfSet* set,
                                                 const SpeakerPlant* speakers) {
    return designCrosstalkWithDelay(p, rate, B, c, 0, set, speakers);
}

std::unique_ptr<CrosstalkFilter> designCrosstalkWithDelay(const ms_crosstalk_params& p, float rate, std::uint32_t B,
    double c, std::uint32_t modelingDelayFrames, const hrtf::HrtfSet* set, const SpeakerPlant* speakers) {
    if (!valid(p) || !(rate > 0.0f) || B == 0) return nullptr;
    const unsigned taps = rate > 64000.0f ? 4096 : 2048;
    if (modelingDelayFrames > taps / 4) return nullptr;
    if (speakers && !speakers->on) speakers = nullptr;
    if (set && (set->sampleRate != rate || set->directions < 4 || set->taps == 0)) set = nullptr;
    auto f = std::make_unique<CrosstalkFilter>();
    f->taps = rate > 64000.0f ? 4096 : 2048;  // About 43 ms: fine enough in the bass that the band edge stays put.
    f->blockFrames = B;
    f->partitions = (f->taps + B - 1) / B;
    // The modelling delay. The regularised inverse rings on both sides of its main tap, longest in the bass, where the two ears' paths differ
    // least; an eighth of the filter, 5.3 ms at 48 kHz, holds that ringing, where a sixteenth gives up about 7 dB of cancellation.
    f->latencyFrames = modelingDelayFrames ? modelingDelayFrames : f->taps / 8;

    f->fadeBlocks = std::max(1u, p.crossfade_blocks);

    // The head positions the inverse is fitted over: the one given, a cross around it in the horizontal plane, the head turned either way,
    // and raised and lowered (each a pair, when its range is set).
    const double yaw = p.head_yaw_degrees * kPiD / 180.0, rho = p.robust_radius_m;
    const double turn = p.robust_yaw_degrees * kPiD / 180.0, rise = p.robust_height_m;
    std::vector<Head> heads{{p.head_x_m, p.head_z_m, yaw}};
    if (rho > 0.0)
        for (const auto& [dx, dz] : {std::pair{rho, 0.0}, std::pair{-rho, 0.0}, std::pair{0.0, rho}, std::pair{0.0, -rho}})
            heads.push_back({p.head_x_m + dx, p.head_z_m + dz, yaw});
    if (turn > 0.0)
        for (double t : {turn, -turn}) heads.push_back({p.head_x_m, p.head_z_m, yaw + t});
    if (rise > 0.0)
        for (double dy : {rise, -rise}) heads.push_back({p.head_x_m, p.head_z_m, yaw, dy});
    const double K = static_cast<double>(heads.size());

    // Design on a grid four times the filter. The band is applied to the plant: inside it the canceller sees the plant, outside it plain
    // stereo, so the canceller is plain stereo there by construction and nothing has to be blended (blending a finished inverse with
    // plain stereo crosses two responses of very different phase at the band edge, which rings far longer than the filter).
    // Each bin's inverse is the regularised least-squares fit over the heads, C = (sum H* H + K beta I)^-1 sum H*. A single plant's
    // singular values s come out as s / (s^2 + beta), at most 1 / (2 sqrt(beta)): beta is set by the boost cap and is the same at every
    // frequency (plain Tikhonov, Kirkeby and Nelson 1996). The band edges are handled only by blending the plant towards plain stereo
    // above, never by shaping beta over frequency: a regulariser constant in a band and growing outside it is claimed in US 11778383,
    // so the design keeps one constant beta.
    const std::uint32_t N = 4 * f->taps, bins = N / 2;
    const auto betaFor = [](double db) {
        const double cap = std::pow(10.0, db / 20.0);
        return 1.0 / (4.0 * cap * cap);
    };
    const double beta = betaFor(p.max_boost_db);
    // The head at index heads.size() is the centre, the reference. A measured plant looks each head's directions up once.
    std::unique_ptr<MeasuredPlant> measured;
    std::vector<MeasuredPlant::Prepared> prepared;
    const Head centre{0.0, 0.0, 0.0};
    if (set) {
        measured = std::make_unique<MeasuredPlant>(*set, N);
        for (const Head& head : heads) prepared.push_back(measured->prepare(p, head));
        prepared.push_back(measured->prepare(p, centre));
    }
    const auto plantAt = [&](std::size_t index, std::uint32_t k, double hz) {
        return measured ? measured->at(p, prepared[index], k, c) : rawPlant(p, index < heads.size() ? heads[index] : centre, hz, c);
    };
    std::vector<Matrix> C(bins + 1);
    std::vector<double> nearPower(bins + 1), weight(bins + 1);
    std::vector<Matrix> plants;
    plants.reserve(heads.size());
    for (std::uint32_t k = 0; k <= bins; ++k) {
        const double hz = static_cast<double>(k) * rate / N;
        weight[k] = bandWeight(hz, p.low_hz, p.high_hz);
        const Complex reference = plantAt(heads.size(), k, hz)[0][0];
        plants.clear();
        // A calibrated speaker's own magnitude and delay scale every path from it (the columns); the reference stays the ideal speaker,
        // so the inverse also undoes what the speakers add, within the same boost cap.
        const Complex speaker[2] = {speakers ? speakerPlantFactor(*speakers, 0, hz) : 1.0, speakers ? speakerPlantFactor(*speakers, 1, hz) : 1.0};
        Matrix normal{}, adjointSum{};
        for (std::size_t index = 0; index < heads.size(); ++index) {
            Matrix h = plantAt(index, k, hz);
            for (int i = 0; i < 2; ++i)
                for (int j = 0; j < 2; ++j) h[i][j] = weight[k] * h[i][j] * speaker[j] / reference + (i == j ? 1.0 - weight[k] : 0.0);
            const Matrix ha = adjoint(h), hh = multiply(ha, h);
            for (int i = 0; i < 2; ++i)
                for (int j = 0; j < 2; ++j) {
                    normal[i][j] += hh[i][j];
                    adjointSum[i][j] += ha[i][j];
                }
            plants.push_back(h);
        }
        normal[0][0] += K * beta;
        normal[1][1] += K * beta;
        C[k] = multiply(inverse(normal), adjointSum);
        // What reaches each near ear from its own channel, over the heads: the canceller's own colour.
        double power = 0.0;
        for (const Matrix& h : plants) {
            const Matrix total = multiply(h, C[k]);
            power += 0.5 * (std::norm(total[0][0]) + std::norm(total[1][1]));
        }
        nearPower[k] = power / K;
    }

    // The correction: the inverse of that colour, smoothed over a third of an octave, held to 6 dB and only inside the band.
    if (p.equalize) {
        std::vector<double> prefix(bins + 2, 0.0);
        for (std::uint32_t k = 0; k <= bins; ++k) prefix[k + 1] = prefix[k] + nearPower[k];
        const double limit = std::pow(10.0, 6.0 / 20.0), third = std::pow(2.0, 1.0 / 6.0);
        for (std::uint32_t k = 1; k <= bins; ++k) {
            const auto lo = static_cast<std::uint32_t>(std::max(1.0, std::floor(k / third)));
            const auto hi = static_cast<std::uint32_t>(std::min<double>(bins, std::ceil(k * third)));
            const double mean = (prefix[hi + 1] - prefix[lo]) / (hi + 1 - lo);
            const double gain = std::clamp(1.0 / std::sqrt(std::max(mean, 1e-12)), 1.0 / limit, limit);
            const double applied = 1.0 + weight[k] * (gain - 1.0);
            for (auto& row : C[k])
                for (Complex& v : row) v *= applied;
        }
    }

    // Impulse responses by the inverse FFT, which sums without the 1/N; then a half-Hann fade over the last eighth of the taps.
    RealFft design(N);
    std::vector<float> re(bins), im(bins), time(N);
    for (int speaker = 0; speaker < 2; ++speaker)
        for (int channel = 0; channel < 2; ++channel) {
            const auto value = [&](std::uint32_t k) { return C[k][speaker][channel] * std::polar(1.0, -2.0 * kPiD * k / N * f->latencyFrames); };
            re[0] = static_cast<float>(value(0).real());
            im[0] = static_cast<float>(value(bins).real());
            for (std::uint32_t k = 1; k < bins; ++k) {
                const Complex v = value(k);
                re[k] = static_cast<float>(v.real());
                im[k] = static_cast<float>(v.imag());
            }
            design.inverse(re.data(), im.data(), time.data());
            std::vector<float>& out = f->impulse[speaker][channel];
            out.assign(f->taps, 0.0f);
            const std::uint32_t fade = f->taps / 8;
            for (std::uint32_t n = 0; n < f->taps; ++n) {
                double g = 1.0;
                if (n >= f->taps - fade) g = 0.5 * (1.0 + std::cos(kPiD * (n - (f->taps - fade) + 1) / fade));
                out[n] = static_cast<float>(time[n] / N * g);
            }
        }

    // Partition spectra, as the engine's convolutions take them: each block of taps zero-padded to two blocks.
    RealFft fft(2 * B);
    f->re.reset(4ull * f->partitions * B);
    f->im.reset(4ull * f->partitions * B);
    std::vector<float> segment(2 * B);
    for (std::uint32_t pair = 0; pair < 4; ++pair) {
        const std::vector<float>& taps = f->impulse[pair / 2][pair % 2];
        for (std::uint32_t part = 0; part < f->partitions; ++part) {
            std::fill(segment.begin(), segment.end(), 0.0f);
            for (std::uint32_t t = 0; t < B && part * B + t < f->taps; ++t) segment[t] = taps[part * B + t];
            const std::size_t at = (static_cast<std::size_t>(pair) * f->partitions + part) * B;
            fft.forward(segment.data(), f->re.data() + at, f->im.data() + at);
        }
    }
    return f;
}

namespace {

// Hears a canceller through a plant over the evaluation band: the canceller's spectra and the target binaural spectra are taken once,
// then each head costs one plant per bin.
class Evaluator {
public:
    Evaluator(const CrosstalkFilter* filter, const ms_crosstalk_params& heard, float rate, double c, const hrtf::HrtfSet* set)
        : heard_(heard), c_(c) {
        if (set && (set->sampleRate != rate || set->directions < 4 || set->taps == 0)) set = nullptr;
        N_ = 4096;
        while (filter && N_ < filter->taps) N_ *= 2;
        if (set) measured_ = std::make_unique<MeasuredPlant>(*set, N_);
        kLow_ = static_cast<std::uint32_t>(std::ceil(150.0 * N_ / rate));
        kHigh_ = std::min(N_ / 2 - 1, static_cast<std::uint32_t>(std::floor(7200.0 * N_ / rate)));
        const std::uint32_t count = kHigh_ - kLow_ + 1;
        hz_.resize(count);
        for (std::uint32_t i = 0; i < count; ++i) hz_[i] = static_cast<double>(kLow_ + i) * rate / N_;
        // The canceller's response at each bin, from its taps (the FFT sums without a scale and doubles, as MeasuredPlant's does).
        if (filter) {
            C_.resize(count);
            RealFft fft(N_);
            std::vector<float> time(N_), re(N_ / 2), im(N_ / 2);
            for (int s = 0; s < 2; ++s)
                for (int ch = 0; ch < 2; ++ch) {
                    std::fill(time.begin(), time.end(), 0.0f);
                    std::copy(filter->impulse[s][ch].begin(), filter->impulse[s][ch].end(), time.begin());
                    fft.forward(time.data(), re.data(), im.data());
                    for (std::uint32_t i = 0; i < count; ++i) C_[i][s][ch] = Complex(0.5 * re[kLow_ + i], 0.5 * im[kLow_ + i]);
                }
        }
        // The binaural targets: a spherical head's far-field response for each source.
        constexpr double azimuths[kSources] = {30.0, 60.0, 90.0, -30.0, -60.0, -90.0};
        target_.resize(count);
        for (std::uint32_t i = 0; i < count; ++i)
            for (int src = 0; src < kSources; ++src) {
                const double az = azimuths[src] * kPiD / 180.0, omega = 2.0 * kPiD * hz_[i];
                for (int ear = 0; ear < 2; ++ear) {
                    const double side = ear == 0 ? -1.0 : 1.0;
                    const double theta = std::acos(std::clamp(side * -std::sin(az), -1.0, 1.0));
                    target_[i][src][ear] = shadow(omega, theta, heard.head_radius_m, c) * std::polar(1.0, -omega * earDelay(theta, heard.head_radius_m, c));
                }
            }
        // Lag tables: 10 us steps for the ITD below 1.5 kHz, a sample for the IACC; both within 1 ms.
        for (double tau = -1e-3; tau <= 1e-3 + 1e-9; tau += 1e-5) itdLags_.push_back(tau);
        for (double tau = -std::floor(1e-3 * rate) / rate; tau <= 1e-3 + 1e-9; tau += 1.0 / rate) iaccLags_.push_back(tau);
        for (std::uint32_t i = 0; i < count; ++i) {
            if (hz_[i] >= 200.0 && hz_[i] <= 1500.0) itdBins_.push_back(i);
            if (hz_[i] >= 200.0 && hz_[i] <= 7000.0) iaccBins_.push_back(i);
        }
        const auto table = [&](const std::vector<double>& lags, const std::vector<std::uint32_t>& bins) {
            std::vector<Complex> t(lags.size() * bins.size());
            for (std::size_t l = 0; l < lags.size(); ++l)
                for (std::size_t b = 0; b < bins.size(); ++b) t[l * bins.size() + b] = std::polar(1.0, 2.0 * kPiD * hz_[bins[b]] * lags[l]);
            return t;
        };
        itdTable_ = table(itdLags_, itdBins_);
        iaccTable_ = table(iaccLags_, iaccBins_);
        std::vector<std::array<Complex, 2>> ears(count);
        for (int src = 0; src < kSources; ++src) {
            for (std::uint32_t i = 0; i < count; ++i) ears[i] = target_[i][src];
            targetItd_[src] = itd(ears);
            targetIacc_[src] = iacc(ears);
        }
    }

    CrosstalkEvaluation at(const Head& head) {
        CrosstalkEvaluation out;
        const std::uint32_t count = kHigh_ - kLow_ + 1;
        MeasuredPlant::Prepared prepared;
        if (measured_) prepared = measured_->prepare(heard_, head);
        std::vector<Matrix>& E = ears_;
        E.resize(count);
        for (std::uint32_t i = 0; i < count; ++i) {
            const Matrix h = measured_ ? measured_->at(heard_, prepared, kLow_ + i, c_) : rawPlant(heard_, head, hz_[i], c_);
            E[i] = C_.empty() ? h : multiply(h, C_[i]);
        }
        // Separation per third octave.
        double sum = 0.0;
        out.worstBandDb = INFINITY;
        for (int b = 0; b < kCrosstalkBands; ++b) {
            const double fc = 1000.0 * std::pow(2.0, (b - 7) / 3.0), lo = fc * std::pow(2.0, -1.0 / 6.0), hi = fc * std::pow(2.0, 1.0 / 6.0);
            double near[2] = {0.0, 0.0}, far[2] = {0.0, 0.0};
            for (std::uint32_t i = 0; i < count; ++i) {
                if (hz_[i] < lo || hz_[i] >= hi) continue;
                near[0] += std::norm(E[i][0][0]);
                far[0] += std::norm(E[i][1][0]);
                near[1] += std::norm(E[i][1][1]);
                far[1] += std::norm(E[i][0][1]);
            }
            out.bandHz[b] = fc;
            out.separationDb[b] = 5.0 * (std::log10(near[0] / far[0]) + std::log10(near[1] / far[1]));
            sum += out.separationDb[b];
            out.worstBandDb = std::min(out.worstBandDb, out.separationDb[b]);
        }
        out.meanDb = sum / kCrosstalkBands;
        // ITD and IACC of each source's ear signals against its target's.
        std::vector<std::array<Complex, 2>>& ears = signal_;
        ears.resize(count);
        for (int src = 0; src < kSources; ++src) {
            for (std::uint32_t i = 0; i < count; ++i) {
                const auto& t = target_[i][src];
                ears[i] = {E[i][0][0] * t[0] + E[i][0][1] * t[1], E[i][1][0] * t[0] + E[i][1][1] * t[1]};
            }
            out.itdErrorUs += std::fabs(itd(ears) - targetItd_[src]) * 1e6 / kSources;
            out.iaccError += std::fabs(iacc(ears) - targetIacc_[src]) / kSources;
        }
        return out;
    }

private:
    static constexpr int kSources = 6;
    // The cross-correlation of the two ears at a lag, from the cross-spectrum over some bins.
    double correlation(const std::vector<std::array<Complex, 2>>& ears, const std::vector<std::uint32_t>& bins, const Complex* row) const {
        double r = 0.0;
        for (std::size_t b = 0; b < bins.size(); ++b) r += (ears[bins[b]][0] * std::conj(ears[bins[b]][1]) * row[b]).real();
        return r;
    }
    double itd(const std::vector<std::array<Complex, 2>>& ears) const {
        const std::size_t n = itdLags_.size(), m = itdBins_.size();
        std::size_t best = 0;
        double bestR = -INFINITY, before = 0.0, after = 0.0;
        std::vector<double> r(n);
        for (std::size_t l = 0; l < n; ++l) {
            r[l] = correlation(ears, itdBins_, itdTable_.data() + l * m);
            if (r[l] > bestR) bestR = r[l], best = l;
        }
        double tau = itdLags_[best];
        if (best > 0 && best + 1 < n) {
            before = r[best - 1], after = r[best + 1];
            const double denom = before - 2.0 * bestR + after;
            if (denom < 0.0) tau += 0.5 * (before - after) / denom * 1e-5;
        }
        return tau;
    }
    double iacc(const std::vector<std::array<Complex, 2>>& ears) const {
        const std::size_t m = iaccBins_.size();
        double energy[2] = {0.0, 0.0}, best = 0.0;
        for (std::uint32_t i : iaccBins_)
            for (int ear = 0; ear < 2; ++ear) energy[ear] += std::norm(ears[i][ear]);
        for (std::size_t l = 0; l < iaccLags_.size(); ++l) best = std::max(best, std::fabs(correlation(ears, iaccBins_, iaccTable_.data() + l * m)));
        return best / std::sqrt(std::max(energy[0] * energy[1], 1e-300));
    }

    ms_crosstalk_params heard_;
    double c_;
    std::uint32_t N_ = 0, kLow_ = 0, kHigh_ = 0;
    std::unique_ptr<MeasuredPlant> measured_;
    std::vector<double> hz_;
    std::vector<Matrix> C_, ears_;
    std::vector<std::array<std::array<Complex, 2>, kSources>> target_;
    std::vector<std::array<Complex, 2>> signal_;
    std::vector<double> itdLags_, iaccLags_;
    std::vector<std::uint32_t> itdBins_, iaccBins_;
    std::vector<Complex> itdTable_, iaccTable_;
    double targetItd_[kSources]{}, targetIacc_[kSources]{};
};

}  // namespace

CrosstalkEvaluation evaluateCrosstalk(const CrosstalkFilter* filter, const ms_crosstalk_params& heard, float rate, double c, const hrtf::HrtfSet* set) {
    Evaluator evaluator(filter, heard, rate, c, set);
    return evaluator.at({heard.head_x_m, heard.head_z_m, heard.head_yaw_degrees * kPiD / 180.0});
}

CrosstalkGridSummary evaluateCrosstalkGrid(const CrosstalkFilter* filter, const ms_crosstalk_params& heard, float rate, double c,
                                           const hrtf::HrtfSet* set, const CrosstalkGridSpec& spec) {
    Evaluator evaluator(filter, heard, rate, c, set);
    const auto steps = [](double max, int n) {
        std::vector<double> v;
        for (int i = 0; i < std::max(1, n); ++i) v.push_back(n <= 1 ? 0.0 : -max + 2.0 * max * i / (n - 1));
        return v;
    };
    const double yaw = heard.head_yaw_degrees * kPiD / 180.0;
    std::vector<double> means, itds, iaccs;
    std::vector<double> bands[kCrosstalkBands];
    CrosstalkGridSummary out;
    out.worstBandDb = INFINITY;
    for (double dx : steps(spec.xMax, spec.xSteps))
        for (double dz : steps(spec.zMax, spec.zSteps))
            for (double dyaw : steps(spec.yawMaxDegrees, spec.yawSteps))
                for (double dy : steps(spec.heightMax, spec.heightSteps)) {
                    const CrosstalkEvaluation e = evaluator.at({heard.head_x_m + dx, heard.head_z_m + dz, yaw + dyaw * kPiD / 180.0, dy});
                    means.push_back(e.meanDb);
                    itds.push_back(e.itdErrorUs);
                    iaccs.push_back(e.iaccError);
                    for (int b = 0; b < kCrosstalkBands; ++b) bands[b].push_back(e.separationDb[b]);
                    out.worstBandDb = std::min(out.worstBandDb, e.worstBandDb);
                }
    const auto median = [](std::vector<double> v) {
        std::sort(v.begin(), v.end());
        const std::size_t n = v.size();
        return n % 2 ? v[n / 2] : 0.5 * (v[n / 2 - 1] + v[n / 2]);
    };
    out.points = static_cast<int>(means.size());
    out.centreMeanDb = evaluator.at({heard.head_x_m, heard.head_z_m, yaw}).meanDb;
    out.medianMeanDb = median(means);
    out.worstMeanDb = *std::min_element(means.begin(), means.end());
    out.medianItdErrorUs = median(itds);
    out.worstItdErrorUs = *std::max_element(itds.begin(), itds.end());
    out.medianIaccError = median(iaccs);
    out.worstIaccError = *std::max_element(iaccs.begin(), iaccs.end());
    for (int b = 0; b < kCrosstalkBands; ++b) {
        out.bandMedianDb[b] = median(bands[b]);
        out.bandWorstDb[b] = *std::min_element(bands[b].begin(), bands[b].end());
    }
    return out;
}

}  // namespace mspatial::core
