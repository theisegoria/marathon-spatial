// SPDX-License-Identifier: Apache-2.0
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "core/AirAbsorption.hpp"
#include <cassert>
#include <complex>
#include <cstdio>
using namespace mspatial::core;
static double response(const Biquad &q, double hz, double rate) {
    auto z = std::polar(1.0, -2 * M_PI * hz / rate);
    return 20 * std::log10(std::abs((double(q.b0) + double(q.b1) * z + double(q.b2) * z * z) /
                                    (1.0 + double(q.a1) * z + double(q.a2) * z * z)));
}
static double firResponse(const float *kernel, double hz, double rate) {
    std::complex<double> h{};
    for (unsigned i = 0; i < AirAbsorptionBank::taps; ++i)
        h += double(kernel[i]) * std::polar(1.0, -2 * M_PI * hz * i / rate);
    return 20 * std::log10(std::max(std::abs(h), 1e-12));
}
#ifdef MS_AIR_ENGINE_TESTS
static std::vector<float> engineRender(int quality) {
    ms_engine_desc description;
    ms_engine_desc_default(&description);
    description.block_frames = 128;
    description.max_sources = 1;
    ms_speaker_layout_preset(MS_SPEAKERS_STEREO, &description.speakers);
    ms_engine *engine = nullptr;
    assert(ms_engine_create(&description, &engine) == MS_OK);
    if (quality >= 0)
        assert(ms_engine_set_air_absorption_quality(engine, static_cast<ms_air_absorption_quality>(quality)) == MS_OK);
    std::vector<float> input(4096), result(4096), right(4096);
    for (unsigned i = 0; i < input.size(); ++i)
        input[i] = .05f * std::sin(float(i) * 2 * float(M_PI) * 16000 / 48000);
    ms_buffer buffer{};
    ms_source source{};
    assert(ms_buffer_create(engine, input.data(), unsigned(input.size()), 1, 48000, &buffer) == MS_OK);
    assert(ms_source_create(engine, &source) == MS_OK);
    assert(ms_source_set_buffer(engine, source, buffer, 0, 1) == MS_OK);
    ms_source_params parameters;
    ms_source_params_default(&parameters);
    parameters.position = {0, 0, -100};
    parameters.distance_model = MS_DISTANCE_NONE;
    assert(ms_source_set_params(engine, source, &parameters) == MS_OK);
    assert(ms_source_play(engine, source, 0) == MS_OK);
    assert(ms_engine_commit(engine) == MS_OK);
    float *channels[] = {result.data(), right.data()};
    ms_engine_render_speakers(engine, channels, unsigned(result.size()));
    for (float value : result)
        assert(std::isfinite(value));
    ms_engine_destroy(engine);
    return result;
}
#endif
int main() {
    constexpr float rate = 48000, temperature = 20, humidity = 50;
    AirAbsorptionBank bank(rate, temperature, humidity);
    std::array<float, AirAbsorptionBank::taps> kernel{};
    double aa = 0, ab = 0, bb = 0, ay = 0, by = 0;
    for (unsigned i = 0; i < 10; ++i) {
        const double hz = 1000 * std::pow(16.0, i / 9.0), y = airAttenuationDbPerMetre(hz, temperature, humidity);
        const double a = response(designHighShelf(4000, 6, rate), hz, rate) / 6,
                     b = response(designHighShelf(12000, 6, rate), hz, rate) / 6;
        aa += a * a;
        ab += a * b;
        bb += b * b;
        ay += a * y;
        by += b * y;
    }
    const float gain1 = float(std::max(0.0, (ay * bb - by * ab) / (aa * bb - ab * ab)));
    const float gain2 = float(std::max(0.0, (by * aa - ay * ab) / (aa * bb - ab * ab)));
    double worst = 0, legacyWorst = 0;
    for (float metres : {1.f, 10.f, 50.f, 100.f, 100.5f, 200.f}) {
        bank.coefficients(metres, kernel.data());
        const auto first = designHighShelf(4000, -gain1 * metres, rate),
                   second = designHighShelf(12000, -gain2 * metres, rate);
        for (unsigned i = 0; i <= 160; ++i) {
            const double hz = 100 * std::pow(160.0, i / 160.0),
                         target = -airAttenuationDbPerMetre(hz, temperature, humidity) * metres;
            if (target < -80)
                continue; // The documented accuracy domain excludes numerically inaudible stop-band tails.
            const double error = std::abs(firResponse(kernel.data(), hz, rate) - target);
            worst = std::max(worst, error);
            if (metres == 100)
                legacyWorst =
                    std::max(legacyWorst, std::abs(response(first, hz, rate) + response(second, hz, rate) - target));
        }
    }
    std::printf("Air ISO curve: full-band worst %.6f dB (1..200 m), legacy worst %.6f dB (100 m), 100 Hz..16 kHz, targets "
                "above -80 dB\n",
                worst, legacyWorst);
    assert(worst < .25 && worst < legacyWorst * .1);
    bank.coefficients(0, kernel.data());
    assert(kernel[0] == 1);
    for (unsigned i = 1; i < kernel.size(); ++i)
        assert(kernel[i] == 0);
    std::vector<float> a(4096), b;
    for (unsigned i = 0; i < a.size(); ++i)
        a[i] = std::sin(float(i) * .17f);
    b = a;
    AirAbsorptionState first, second;
    first.process(bank, 37.5f, a.data(), unsigned(a.size()));
    for (unsigned offset = 0; offset < b.size();) {
        const unsigned n = std::min(113u, unsigned(b.size() - offset));
        second.process(bank, 37.5f, b.data() + offset, n);
        offset += n;
    }
    assert(a == b);
    // Against the filter written directly: every tap's coefficient glides from the previous distance's to this one's over a call, and
    // the input history is a ring. The state's two-FIR form is the same filter; only the order of rounding differs.
    {
        constexpr unsigned taps = AirAbsorptionBank::taps;
        std::array<float, taps> ring{}, from{}, to{};
        unsigned cursor = 0;
        bool primed = false;
        const auto direct = [&](float metres, float *x, unsigned frames) {
            bank.coefficients(metres, to.data());
            if (!primed) {
                from = to;
                primed = true;
            }
            for (unsigned n = 0; n < frames; ++n) {
                ring[cursor] = x[n];
                const double f = double(n + 1) / frames;
                double sum = 0;
                for (unsigned k = 0; k < taps; ++k)
                    sum += double(ring[(cursor - k) & (taps - 1)]) * (double(from[k]) + f * (double(to[k]) - double(from[k])));
                x[n] = float(sum);
                cursor = (cursor + 1) & (taps - 1);
            }
            from = to;
        };
        std::vector<float> fast(6000), slow;
        for (unsigned i = 0; i < fast.size(); ++i)
            fast[i] = .5f * std::sin(float(i) * .031f) + .25f * std::sin(float(i) * 1.7f);
        slow = fast;
        AirAbsorptionState state;
        const float metres[] = {10, 12.5f, 12.5f, 30, 0, 255, 300, 3};
        const unsigned lengths[] = {256, 128, 700, 64, 1000, 333, 512, 3007};
        float worst = 0, peak = 0;
        for (unsigned call = 0, at = 0; call < 8; at += lengths[call], ++call) {
            state.process(bank, metres[call], fast.data() + at, lengths[call]);
            direct(metres[call], slow.data() + at, lengths[call]);
        }
        for (unsigned i = 0; i < fast.size(); ++i) {
            worst = std::max(worst, std::abs(fast[i] - slow[i]));
            peak = std::max(peak, std::abs(slow[i]));
        }
        std::printf("Air FIR against the direct glide: worst difference %.3g at peak %.3g over distance changes and odd lengths\n",
                    double(worst), double(peak));
        assert(worst < 1e-5f * std::max(peak, 1.f));
    }
    std::array<float, AirAbsorptionBank::taps> limit{};
    bank.coefficients(256, kernel.data());
    bank.coefficients(1000, limit.data());
    assert(kernel == limit);
    puts("Air tests passed: bypass identity, fixed-distance chunk invariance, explicit horizon clamp.");
#ifdef MS_AIR_ENGINE_TESTS
    const auto original = engineRender(-1), explicitLegacy = engineRender(MS_AIR_ABSORPTION_LEGACY);
    assert(original == explicitLegacy);
    assert(original != engineRender(MS_AIR_ABSORPTION_FULL_BAND));
    puts("Air engine integration passed: legacy output bit-identical, full-band finite and active.");
#endif
}
