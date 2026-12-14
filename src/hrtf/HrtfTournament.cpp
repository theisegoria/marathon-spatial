// SPDX-License-Identifier: Apache-2.0
// "Find My HRTF" as an adaptive tournament: the C version of Studio's HRTFTournament (apps/MarathonSpatialStudio, StudioKit), step for
// step and draw for draw, so a host and Studio agree on the trials for a seed and the answers given.
#include "marathon_spatial/marathon_spatial_hrtf_catalogue.h"

#include <algorithm>
#include <cmath>
#include <new>
#include <numeric>
#include <string>
#include <vector>

namespace {

// SplitMix64, with Gamma by Marsaglia and Tsang (shapes here are always at least 1), as Studio's Rng.
struct Rng {
    std::uint64_t state;
    explicit Rng(std::uint64_t seed) : state(seed) {}
    std::uint64_t next() {
        state += 0x9E3779B97F4A7C15ull;
        std::uint64_t z = state;
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31);
    }
    double uniform() { return (static_cast<double>(next() >> 11) + 0.5) / static_cast<double>(1ull << 53); }
    double normal() {
        const double radius = std::sqrt(-2.0 * std::log(uniform()));  // Swift evaluates left to right: the log's draw first.
        return radius * std::cos(2.0 * M_PI * uniform());
    }
    double gamma(double shape) {
        const double d = shape - 1.0 / 3.0, c = 1.0 / std::sqrt(9.0 * d);
        for (;;) {
            const double x = normal(), v0 = 1.0 + c * x;
            if (v0 <= 0.0) continue;
            const double v = v0 * v0 * v0, u = uniform();
            if (std::log(u) < 0.5 * x * x + d - d * v + d * std::log(v)) return d * v;
        }
    }
    double beta(double a, double b) {
        const double x = gamma(a), y = gamma(b);
        return x / (x + y);
    }
};

struct Trial {
    std::uint32_t candidate, round;
    bool behind, below;
    float azimuth, elevation;
};

struct Round {
    ms_hrtf_round_kind kind;
    std::uint32_t firstTrial;
};

}  // namespace

struct ms_hrtf_tournament {
    std::vector<std::string> candidates;
    ms_hrtf_tournament_settings settings{};
    std::uint64_t seed{};
    std::vector<double> priorHits;
    std::vector<Trial> trials;
    std::vector<std::uint8_t> answers;  // bit 0 behind, bit 1 below
    std::vector<Round> rounds;
    std::vector<double> probabilities, hits, misses;
    std::vector<std::uint32_t> meet;
    bool finished{};
    Rng rng{0};

    static std::uint32_t score(const Trial& t, std::uint8_t answer) {
        return (t.behind == ((answer & 1) != 0) ? 1u : 0u) + (t.below == ((answer & 2) != 0) ? 1u : 0u);
    }

    // Candidates by probability, then posterior mean, then their own order.
    std::vector<std::uint32_t> order() const {
        std::vector<std::uint32_t> o(candidates.size());
        std::iota(o.begin(), o.end(), 0u);
        std::sort(o.begin(), o.end(), [&](std::uint32_t a, std::uint32_t b) {
            if (probabilities[a] != probabilities[b]) return probabilities[a] > probabilities[b];
            const double ma = hits[a] / (hits[a] + misses[a]), mb = hits[b] / (hits[b] + misses[b]);
            return ma != mb ? ma > mb : a < b;
        });
        return o;
    }

    std::vector<std::uint32_t> contenders() const {
        const auto o = order();
        std::vector<std::uint32_t> out;
        for (const std::uint32_t i : o)
            if (probabilities[i] >= settings.contender_floor || i == o.front()) out.push_back(i);
        return out;
    }

    void schedule(std::uint32_t head, Rng& r) {
        const bool behind = (r.next() & 1) != 0;
        const bool below = (r.next() & 1) != 0;
        const double sign = (r.next() & 1) == 0 ? 1.0 : -1.0;
        trials.push_back({head, static_cast<std::uint32_t>(rounds.size()), behind, below, static_cast<float>(sign * (behind ? 150.0 : 30.0)),
                          below ? -25.0f : 35.0f});
    }

    // Top-two Thompson sampling: the head whose sampled hit rate is highest, or half the time the head that beats it in a resample.
    std::uint32_t pick(const std::vector<std::uint32_t>& field, Rng& r) const {
        if (field.size() <= 1) return field.empty() ? 0u : field.front();
        const auto top = [&](Rng& g) {
            std::uint32_t best = field.front();
            double bestValue = -1.0;
            for (const std::uint32_t i : field) {
                const double v = g.beta(hits[i], misses[i]);
                if (v > bestValue) {
                    best = i;
                    bestValue = v;
                }
            }
            return best;
        };
        const std::uint32_t leader = top(r);
        if (!(r.uniform() < 0.5)) return leader;
        for (int i = 0; i < 50; ++i) {
            const std::uint32_t challenger = top(r);
            if (challenger != leader) return challenger;
        }
        for (const std::uint32_t i : field)
            if (i != leader) return i;
        return leader;
    }

    // Each head's chance of having the highest hit rate, by sampling the posteriors.
    std::vector<double> estimate(Rng r) const {
        std::vector<std::uint32_t> wins(candidates.size(), 0);
        for (std::uint32_t draw = 0; draw < settings.draws; ++draw) {
            std::uint32_t best = 0;
            double bestValue = -1.0;
            for (std::uint32_t i = 0; i < candidates.size(); ++i) {
                const double v = r.beta(hits[i], misses[i]);
                if (v > bestValue) {
                    best = i;
                    bestValue = v;
                }
            }
            ++wins[best];
        }
        std::vector<double> out(candidates.size());
        for (std::size_t i = 0; i < out.size(); ++i) out[i] = static_cast<double>(wins[i]) / static_cast<double>(std::max(1u, settings.draws));
        return out;
    }

    // Rebuilds every trial and posterior from the seed and the answers.
    void replay() {
        const std::size_t k = candidates.size();
        hits.resize(k);
        for (std::size_t i = 0; i < k; ++i) hits[i] = 1.0 + priorHits[i];
        misses.assign(k, 1.0);
        probabilities.assign(k, k ? 1.0 / static_cast<double>(k) : 0.0);
        trials.clear();
        rounds.clear();
        finished = k <= 1;
        if (k <= 1) return;
        Rng r(seed);
        meet.resize(k);
        std::iota(meet.begin(), meet.end(), 0u);
        for (std::size_t i = k - 1; i > 0; --i) std::swap(meet[i], meet[static_cast<std::size_t>(r.next() % (i + 1))]);
        rounds = {{MS_HRTF_ROUND_MEET, 0}};
        schedule(meet[0], r);
        rng = r;
        advance();
    }

    // Takes in every answer not yet scored, scheduling the next trial after each, until the answers run out or the test ends.
    void advance() {
        const std::size_t k = candidates.size();
        Rng r = rng;
        while (answers.size() >= trials.size() && !finished) {
            const std::size_t answered = trials.size() - 1;
            const Trial& t = trials[answered];
            const std::uint32_t s = score(t, answers[answered]);
            hits[t.candidate] += s;
            misses[t.candidate] += 2.0 - s;
            const std::size_t n = trials.size();
            if (n < k) {
                schedule(meet[n], r);
                continue;
            }
            probabilities = estimate(Rng(seed ^ 0xB3570000ull ^ static_cast<std::uint64_t>(n)));
            const double best = *std::max_element(probabilities.begin(), probabilities.end());
            if (n >= settings.max_trials || (n >= std::max<std::size_t>(settings.min_trials, k) && best >= settings.confidence_target)) {
                finished = true;
                break;
            }
            const auto running = contenders();
            const ms_hrtf_round_kind kind = running.size() <= 2 ? MS_HRTF_ROUND_FINAL : MS_HRTF_ROUND_NARROWING;
            if (rounds.back().kind != kind && rounds.back().kind != MS_HRTF_ROUND_FINAL) rounds.push_back({kind, static_cast<std::uint32_t>(n)});
            std::vector<std::uint32_t> field;
            if (rounds.back().kind == MS_HRTF_ROUND_FINAL) {
                const auto o = order();
                field.assign(o.begin(), o.begin() + static_cast<std::ptrdiff_t>(std::min<std::size_t>(2, o.size())));
            } else {
                field = running;
            }
            schedule(pick(field, r), r);
        }
        rng = r;
    }

    const Trial* current() const {
        if (finished || trials.empty() || trials.size() - 1 != answers.size()) return nullptr;
        return &trials.back();
    }
};

extern "C" {

void ms_hrtf_tournament_settings_default(ms_hrtf_tournament_settings* s) {
    if (!s) return;
    s->max_trials = 24;
    s->min_trials = 10;
    s->confidence_target = 0.9f;
    s->contender_floor = 0.05f;
    s->draws = 1000;
}

ms_status ms_hrtf_tournament_create(const char* const* ids, uint32_t count, const float* distances, const ms_hrtf_tournament_settings* settings,
                                    uint64_t seed, ms_hrtf_tournament** out) {
    if (!out || (count && !ids)) return MS_ERR_INVALID_ARGUMENT;
    *out = nullptr;
    auto* t = new (std::nothrow) ms_hrtf_tournament;
    if (!t) return MS_ERR_OUT_OF_MEMORY;
    if (settings) t->settings = *settings;
    else ms_hrtf_tournament_settings_default(&t->settings);
    t->seed = seed;
    for (uint32_t i = 0; i < count; ++i) {
        if (!ids[i]) {
            delete t;
            return MS_ERR_INVALID_ARGUMENT;
        }
        const std::string id = ids[i];
        if (std::find(t->candidates.begin(), t->candidates.end(), id) != t->candidates.end()) continue;
        t->candidates.push_back(id);
        const float d = distances ? distances[i] : -1.0f;
        t->priorHits.push_back(d >= 0.0f ? std::exp(-0.5 * static_cast<double>(d) * static_cast<double>(d)) : 0.0);
    }
    t->replay();
    *out = t;
    return MS_OK;
}

void ms_hrtf_tournament_destroy(ms_hrtf_tournament* t) { delete t; }

uint32_t ms_hrtf_tournament_candidate_count(const ms_hrtf_tournament* t) { return t ? static_cast<uint32_t>(t->candidates.size()) : 0; }

const char* ms_hrtf_tournament_candidate(const ms_hrtf_tournament* t, uint32_t candidate) {
    return t && candidate < t->candidates.size() ? t->candidates[candidate].c_str() : nullptr;
}

ms_status ms_hrtf_tournament_current(const ms_hrtf_tournament* t, ms_hrtf_trial* trial) {
    if (!t || !trial) return MS_ERR_INVALID_ARGUMENT;
    const Trial* c = t->current();
    if (!c) return MS_ERR_NOT_FOUND;
    *trial = {static_cast<uint32_t>(t->trials.size() - 1), c->candidate, c->round, c->behind ? 1u : 0u, c->below ? 1u : 0u, c->azimuth, c->elevation};
    return MS_OK;
}

ms_status ms_hrtf_tournament_answer(ms_hrtf_tournament* t, uint32_t behind, uint32_t below) {
    if (!t) return MS_ERR_INVALID_ARGUMENT;
    if (!t->current()) return MS_ERR_NOT_FOUND;
    t->answers.push_back(static_cast<std::uint8_t>((behind ? 1 : 0) | (below ? 2 : 0)));
    t->advance();
    return MS_OK;
}

ms_status ms_hrtf_tournament_undo(ms_hrtf_tournament* t) {
    if (!t) return MS_ERR_INVALID_ARGUMENT;
    if (t->answers.empty()) return MS_ERR_NOT_FOUND;
    t->answers.pop_back();
    t->replay();
    return MS_OK;
}

void ms_hrtf_tournament_get_state(const ms_hrtf_tournament* t, ms_hrtf_tournament_state* s) {
    if (!s) return;
    *s = {};
    s->leader = s->runner_up = -1;
    if (!t) return;
    s->finished = t->finished ? 1u : 0u;
    s->answered = static_cast<uint32_t>(t->answers.size());
    s->round_kind = t->rounds.empty() ? MS_HRTF_ROUND_MEET : t->rounds.back().kind;
    if (t->candidates.empty()) return;
    const auto o = t->order();
    s->leader = static_cast<int32_t>(o.front());
    if (t->finished && o.size() > 1) s->runner_up = static_cast<int32_t>(o[1]);
    s->confidence = static_cast<float>(t->probabilities[o.front()]);
    s->contenders = static_cast<uint32_t>(t->contenders().size());
}

uint32_t ms_hrtf_tournament_probabilities(const ms_hrtf_tournament* t, float* p, uint32_t capacity) {
    if (!t || !p) return 0;
    const auto n = std::min<std::size_t>(capacity, t->probabilities.size());
    for (std::size_t i = 0; i < n; ++i) p[i] = static_cast<float>(t->probabilities[i]);
    return static_cast<uint32_t>(n);
}

}  // extern "C"
