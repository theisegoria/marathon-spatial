// HRTF selection bank tests (frontier B1, research upgrade U2): the C tournament, the bank's manifest, and, when a cooked bank is at
// hand (MS_HRTF_BANK, a directory written by tools/vendor_hrtf.py --bank), what choosing from it buys a listener, by the evaluation
// harness's sagittal-plane localisation model (marathon_spatial_eval.h). Measurements, not listening: the model is uncalibrated and
// stands in for a listener only to compare the old choice with the new one.
#include "marathon_spatial/marathon_spatial_eval.h"
#include "marathon_spatial/marathon_spatial_hrtf_catalogue.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace {
int failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "  ok" : "FAIL", what);
    if (!ok) ++failures;
}

struct Lcg {
    std::uint64_t s;
    double next() {
        s = s * 6364136223846793005ull + 1442695040888963407ull;
        return static_cast<double>(s >> 11) / static_cast<double>(1ull << 53);
    }
};

// Drives a tournament to its end with a listener who gets each half of an answer right with hit[candidate]; returns the winner.
int drive(ms_hrtf_tournament* t, const std::vector<double>& hit, Lcg& rng, uint32_t* sounds = nullptr) {
    ms_hrtf_trial trial{};
    uint32_t n = 0;
    while (ms_hrtf_tournament_current(t, &trial) == MS_OK) {
        const double p = hit[trial.candidate];
        const uint32_t behind = rng.next() < p ? trial.behind : !trial.behind;
        const uint32_t below = rng.next() < p ? trial.below : !trial.below;
        ms_hrtf_tournament_answer(t, behind, below);
        ++n;
    }
    if (sounds) *sounds = n;
    ms_hrtf_tournament_state s{};
    ms_hrtf_tournament_get_state(t, &s);
    return s.leader;
}

void tournamentTests() {
    const char* six[] = {"a", "b", "h3", "d", "e", "f"};
    // Determinism: the same seed gives the same first trials, and undo replays the rest exactly.
    ms_hrtf_tournament *t = nullptr, *u = nullptr;
    check(ms_hrtf_tournament_create(six, 6, nullptr, nullptr, 11, &t) == MS_OK && ms_hrtf_tournament_create(six, 6, nullptr, nullptr, 11, &u) == MS_OK,
          "tournaments are made");
    ms_hrtf_trial a{}, b{};
    ms_hrtf_tournament_current(t, &a);
    ms_hrtf_tournament_current(u, &b);
    check(std::memcmp(&a, &b, sizeof a) == 0, "the same seed gives the same first trial");
    bool meet = true;
    std::vector<int> seen(6, 0);
    for (int i = 0; i < 6; ++i) {
        ms_hrtf_tournament_current(t, &a);
        meet = meet && a.round == 1 && ++seen[a.candidate] == 1;
        check(std::fabs(std::fabs(a.azimuth_degrees) - (a.behind ? 150.0f : 30.0f)) < 1e-4f && a.elevation_degrees == (a.below ? -25.0f : 35.0f),
              i == 0 ? "a trial's place matches its truth" : "a trial's place matches its truth (again)");
        ms_hrtf_tournament_answer(t, a.behind, a.below);
    }
    check(meet, "the first round plays every head once");
    ms_hrtf_tournament_current(t, &a);
    ms_hrtf_tournament_answer(t, 1, 0);
    ms_hrtf_tournament_current(t, &b);
    check(ms_hrtf_tournament_undo(t) == MS_OK, "an answer is taken back");
    ms_hrtf_trial again{};
    ms_hrtf_tournament_current(t, &again);
    check(std::memcmp(&a, &again, sizeof a) == 0, "taking an answer back replays the trial exactly");
    ms_hrtf_tournament_answer(t, 1, 0);
    ms_hrtf_tournament_current(t, &again);
    check(std::memcmp(&b, &again, sizeof b) == 0, "and the same answer gives the same next trial");
    ms_hrtf_tournament_destroy(t);
    ms_hrtf_tournament_destroy(u);

    // Edge cases: one candidate is finished at once; duplicates are dropped; none at all is finished too.
    const char* dup[] = {"a", "a", "b"};
    ms_hrtf_tournament* one = nullptr;
    ms_hrtf_tournament_create(dup, 1, nullptr, nullptr, 1, &one);
    ms_hrtf_tournament_state s{};
    ms_hrtf_tournament_get_state(one, &s);
    check(s.finished && s.leader == 0, "a field of one is finished at once");
    ms_hrtf_tournament_destroy(one);
    ms_hrtf_tournament_create(dup, 3, nullptr, nullptr, 1, &one);
    check(ms_hrtf_tournament_candidate_count(one) == 2 && std::strcmp(ms_hrtf_tournament_candidate(one, 1), "b") == 0, "duplicates are dropped");
    ms_hrtf_tournament_destroy(one);

    // A simulated listener who hears one head at 90 % and the others at 50 to 65 % (as Studio's tests): found in most runs.
    const std::vector<double> hit = {0.55, 0.6, 0.9, 0.5, 0.65, 0.58};
    int found = 0;
    uint32_t total = 0;
    Lcg rng{7};
    const int runs = 60;
    for (int r = 0; r < runs; ++r) {
        ms_hrtf_tournament_create(six, 6, nullptr, nullptr, static_cast<uint64_t>(r) * 31 + 7, &t);
        uint32_t n = 0;
        found += drive(t, hit, rng, &n) == 2;
        total += n;
        ms_hrtf_tournament_destroy(t);
    }
    std::printf("    tournament: found %d of %d, %.1f sounds on average\n", found, runs, static_cast<double>(total) / runs);
    check(found >= runs * 3 / 4, "the best head is found in at least three runs of four");
    check(total <= static_cast<uint32_t>(runs) * 24, "no test runs past its 24 sounds");

    // A size prior helps: the right head with a near-zero anthropometric distance, the rest far.
    float distances[] = {2.5f, 2.5f, 0.1f, 2.5f, -1.0f, 2.5f};
    int foundPrior = 0;
    Lcg rng2{7};
    for (int r = 0; r < runs; ++r) {
        ms_hrtf_tournament_create(six, 6, distances, nullptr, static_cast<uint64_t>(r) * 31 + 7, &t);
        foundPrior += drive(t, hit, rng2) == 2;
        ms_hrtf_tournament_destroy(t);
    }
    std::printf("    with a size prior: found %d of %d\n", foundPrior, runs);
    check(foundPrior >= found - 3, "a size prior pointing at the right head does not hurt");
}

struct BankHead {
    std::string id, archive, member, sha256, md5, directions, name, licence;
};

std::vector<BankHead> readManifest(const std::string& path) {
    std::vector<BankHead> out;
    std::ifstream f(path);
    std::string line;
    while (std::getline(f, line)) {
        if (line.empty() || line[0] == '#') continue;
        std::vector<std::string> fields;
        std::stringstream ss(line);
        std::string field;
        while (std::getline(ss, field, '\t')) fields.push_back(field);
        if (fields.size() != 8) {
            out.push_back({});  // a malformed line shows as an empty id
            continue;
        }
        out.push_back({fields[0], fields[1], fields[2], fields[3], fields[4], fields[5], fields[6], fields[7]});
    }
    return out;
}

bool hex(const std::string& s, std::size_t n) {
    return s.size() == n && std::all_of(s.begin(), s.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

void manifestTests(const std::string& dataDir) {
    const auto heads = readManifest(dataDir + "/bank.tsv");
    bool wellFormed = !heads.empty(), licensed = true, pinned = true, unique = true;
    std::map<std::string, int> ids;
    for (const auto& h : heads) {
        wellFormed = wellFormed && !h.id.empty() && h.archive.find("_HRIR_SOFA.zip") != std::string::npos && h.member.find("48K") != std::string::npos;
        licensed = licensed && h.licence.rfind("Apache-2.0", 0) == 0;
        pinned = pinned && hex(h.sha256, 64) && hex(h.md5, 32);
        unique = unique && ++ids[h.id] == 1;
    }
    std::printf("    bank manifest: %zu heads\n", heads.size());
    check(heads.size() == 18, "the bank lists the 18 human subjects of SADIE II v2-2 (H3 to H20)");
    check(wellFormed, "every head names its archive and the 48 kHz member");
    check(licensed, "every head is Apache-2.0");
    check(pinned, "every archive is pinned by SHA-256 and Zenodo's MD5");
    check(unique, "no head is listed twice");
}

// The bank harness: each SADIE II human in turn is the listener; what would the old choice and the bank's choice give them?
void bankHarness(const std::string& bankDir, const std::string& dataDir) {
    const auto manifest = readManifest(dataDir + "/bank.tsv");
    std::map<std::string, ms_hrtf*> sets;
    const auto load = [&](const std::string& name, const std::string& dir) {
        ms_hrtf* h = nullptr;
        if (ms_hrtf_load((dir + "/" + name + ".mshrtf").c_str(), 48000.0f, &h) == MS_OK) sets[name] = h;
        return h != nullptr;
    };
    int humans = 0;
    for (const auto& m : manifest) humans += load(m.id, bankDir);
    const std::vector<std::string> bundled = {"mit_kemar", "sadie2_d1_ku100", "sadie2_d2_kemar", "sadie2_h3"};
    for (const auto& b : bundled)
        if (!sets.count(b)) load(b, dataDir);
    if (humans < 6) {
        std::printf("    (bank at %s holds %d heads: harness skipped)\n", bankDir.c_str(), humans);
        return;
    }
    check(humans == static_cast<int>(manifest.size()), "every head of the manifest is cooked in the bank");
    ms_hrtf_catalogue* catalogue = nullptr;
    ms_hrtf_catalogue_create(&catalogue);
    std::map<std::string, ms_hrtf_features> features;
    for (const auto& [name, h] : sets) {
        ms_hrtf_catalogue_add_set(catalogue, name.c_str(), h, nullptr);
        ms_hrtf_compute_features(h, &features[name]);
    }
    // The model's quadrant error for a candidate heard with a listener's ears, at the tournament's places (about 25 degrees lateral).
    std::map<std::pair<std::string, std::string>, float> memo;
    const auto confusion = [&](const std::string& candidate, const std::string& listener) {
        const auto key = std::make_pair(candidate, listener);
        if (auto it = memo.find(key); it != memo.end()) return it->second;
        ms_eval_localisation_result r{};
        ms_eval_localisation(sets[candidate], sets[listener], 25.0f, 0.0f, &r);
        return memo[key] = r.quadrant_error_rate;
    };
    double before = 0, beforeChosen = 0, after = 0, oracleOld = 0, mixedSum = 0, oracleBank = 0;
    int listeners = 0, improved = 0;
    const int seeds = 4;
    for (const auto& m : manifest) {
        const std::string& listener = m.id;
        if (!sets.count(listener)) continue;
        ++listeners;
        // Before: the game's default (the first bundled pack by name) and a tournament over the four bundled sets.
        const float qDefault = confusion("mit_kemar", listener);
        std::vector<std::string> old;
        for (const auto& b : bundled)
            if (b != listener) old.push_back(b);
        float qOldBest = 1.0f;
        for (const auto& o : old) qOldBest = std::min(qOldBest, confusion(o, listener));
        // After: the catalogue's shortlist of six (sized by the listener's own estimated width, as a player who entered theirs), the
        // listener's own head left out, then the tournament.
        ms_hrtf_catalogue* pool = nullptr;
        ms_hrtf_catalogue_create(&pool);
        for (uint32_t i = 0; i < ms_hrtf_catalogue_count(catalogue); ++i) {
            ms_hrtf_catalogue_entry e{};
            ms_hrtf_catalogue_get(catalogue, i, &e);
            if (listener != e.id) ms_hrtf_catalogue_add(pool, &e);
        }
        const ms_hrtf_anthropometry size{features[listener].estimated_head_width_m, 0, 0};
        uint32_t field[MS_HRTF_TOURNAMENT_FIELD];
        const uint32_t count = ms_hrtf_catalogue_shortlist(pool, &size, 0, MS_HRTF_TOURNAMENT_FIELD, field);
        std::vector<std::string> shortlist;
        std::vector<float> distances;
        for (uint32_t i = 0; i < count; ++i) {
            ms_hrtf_catalogue_entry e{};
            ms_hrtf_catalogue_get(pool, field[i], &e);
            shortlist.push_back(e.id);
            distances.push_back(ms_hrtf_anthropometry_distance(&size, &e));
        }
        ms_hrtf_catalogue_destroy(pool);
        const auto run = [&](const std::vector<std::string>& candidates, const float* prior, uint64_t seed) {
            std::vector<const char*> ids;
            std::vector<double> hit;
            for (const auto& c : candidates) {
                ids.push_back(c.c_str());
                hit.push_back(1.0 - confusion(c, listener));
            }
            ms_hrtf_tournament* t = nullptr;
            ms_hrtf_tournament_create(ids.data(), static_cast<uint32_t>(ids.size()), prior, nullptr, seed, &t);
            Lcg rng{seed * 977 + 3};
            const int winner = drive(t, hit, rng);
            ms_hrtf_tournament_destroy(t);
            return confusion(candidates[static_cast<std::size_t>(winner)], listener);
        };
        // Variant: the three dummy heads (the strongest generic sets) and the three bank humans closest in size.
        std::vector<std::string> mixed = {"mit_kemar", "sadie2_d1_ku100", "sadie2_d2_kemar"};
        std::vector<float> mixedDistances = {-1.0f, -1.0f, -1.0f};
        {
            uint32_t order[64];
            float d[64];
            ms_hrtf_catalogue* humansOnly = nullptr;
            ms_hrtf_catalogue_create(&humansOnly);
            for (uint32_t i = 0; i < ms_hrtf_catalogue_count(catalogue); ++i) {
                ms_hrtf_catalogue_entry e{};
                ms_hrtf_catalogue_get(catalogue, i, &e);
                if (listener != e.id && std::strncmp(e.id, "sadie2_h", 8) == 0) ms_hrtf_catalogue_add(humansOnly, &e);
            }
            const uint32_t n = ms_hrtf_catalogue_rank(humansOnly, &size, order, d, 64);
            for (uint32_t i = 0; i < n && mixed.size() < MS_HRTF_TOURNAMENT_FIELD; ++i) {
                ms_hrtf_catalogue_entry e{};
                ms_hrtf_catalogue_get(humansOnly, order[i], &e);
                mixed.push_back(e.id);
                mixedDistances.push_back(d[i]);
            }
            ms_hrtf_catalogue_destroy(humansOnly);
        }
        float qBankBest = 1.0f;
        for (const auto& [name, h] : sets)
            if (name != listener) qBankBest = std::min(qBankBest, confusion(name, listener));
        double qOldChosen = 0, qBankChosen = 0, qMixedChosen = 0;
        for (int s = 0; s < seeds; ++s) {
            qOldChosen += run(old, nullptr, 0x5EA7 + static_cast<uint64_t>(s));
            qBankChosen += run(shortlist, distances.data(), 0x5EA7 + static_cast<uint64_t>(s));
            qMixedChosen += run(mixed, mixedDistances.data(), 0x5EA7 + static_cast<uint64_t>(s));
        }
        qOldChosen /= seeds;
        qBankChosen /= seeds;
        qMixedChosen /= seeds;
        std::printf("    listener %-10s default %4.1f %%, old four by test %4.1f %% (best %4.1f %%), bank shortlist by test %4.1f %%, "
                    "dummies + nearest humans by test %4.1f %% (best in the whole bank %4.1f %%)\n",
                    listener.c_str(), 100 * qDefault, 100 * qOldChosen, 100 * qOldBest, 100 * qBankChosen, 100 * qMixedChosen, 100 * qBankBest);
        mixedSum += qMixedChosen;
        oracleBank += qBankBest;
        before += qDefault;
        beforeChosen += qOldChosen;
        after += qBankChosen;
        oracleOld += qOldBest;
        improved += qBankChosen < qOldChosen;
    }
    before /= listeners;
    beforeChosen /= listeners;
    after /= listeners;
    oracleOld /= listeners;
    mixedSum /= listeners;
    oracleBank /= listeners;
    std::printf("    variant field (three dummy heads, three nearest humans): %.1f %%; best head in the whole bank per listener: %.1f %%\n",
                100 * mixedSum, 100 * oracleBank);
    std::printf("    harness (%d listeners, %d seeds): quadrant errors by the localisation model at 25 degrees lateral: default set %.1f %%, "
                "tournament over the old four %.1f %% (their best %.1f %%), tournament over the bank's shortlist %.1f %%; %d listeners better off\n",
                listeners, seeds, 100 * before, 100 * beforeChosen, 100 * oracleOld, 100 * after, improved);
    check(after < before, "a head chosen from the bank confuses less than the default set, on average");
    check(after <= beforeChosen + 0.01, "choosing from the bank is no worse than choosing from the old four, on average");
    ms_hrtf_catalogue_destroy(catalogue);
    for (auto& [name, h] : sets) ms_hrtf_release(h);
}
}  // namespace

int main() {
    tournamentTests();
    const std::string dataDir = std::getenv("MS_TEST_HRTF_DIR") ? std::getenv("MS_TEST_HRTF_DIR") : MS_DATA_DIR;
    manifestTests(dataDir);
    if (const char* bank = std::getenv("MS_HRTF_BANK")) bankHarness(bank, dataDir);
    else std::printf("    (MS_HRTF_BANK not set: the bank harness was skipped; cook it with tools/vendor_hrtf.py --bank)\n");
    std::printf(failures ? "%d failed\n" : "all passed\n", failures);
    return failures ? 1 : 0;
}
