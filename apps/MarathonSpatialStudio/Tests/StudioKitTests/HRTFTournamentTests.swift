import Foundation
@testable import StudioKit
import Testing

/// A listener who localises each candidate at its own hit rate per half answer, with independent noise from a seed.
private struct SimulatedListener {
    var rates: [String: Double]
    var state: UInt64
    mutating func uniform() -> Double {
        state = state &* 6364136223846793005 &+ 1442695040888963407
        return Double(state >> 11) / Double(1 << 53)
    }
    mutating func answer(_ t: HRTFTournament.Trial) -> HRTFTournament.Answer {
        let p = rates[t.set] ?? 0.5
        let side = uniform() < p ? t.truth.side : (t.truth.side == .front ? .behind : .front)
        let height = uniform() < p ? t.truth.height : (t.truth.height == .above ? .below : .above)
        return .init(side, height)
    }
}

private func run(_ t: inout HRTFTournament, _ l: inout SimulatedListener) {
    while let trial = t.current { t.answer(l.answer(trial)) }
}

@Suite struct HRTFTournamentTests {
    private let six = ["ku100", "kemar", "h3", "mit", "sphere", "sphere:0.0800"]

    @Test func theFirstRoundPlaysEveryHeadOnceFromTheFourPlaces() {
        var t = HRTFTournament(candidates: six, seed: 11)
        #expect(t.round?.kind == .meet && t.current?.id == 0 && !t.isFinished)
        var seen: [String] = []
        var l = SimulatedListener(rates: [:], state: 1)
        for _ in six.indices {
            let trial = t.current!
            seen.append(trial.set)
            #expect((trial.truth.side == .front) == (abs(trial.azimuthDegrees) < 90))
            #expect((trial.truth.height == .above) == (trial.elevationDegrees > 0))
            t.answer(l.answer(trial))
        }
        #expect(Set(seen) == Set(six) && seen != six)
        #expect(t.rounds.count == 2 && t.rounds[1].firstTrial == six.count)
        #expect(HRTFTournament(candidates: six, seed: 11).trials.first == HRTFTournament(candidates: six, seed: 11).trials.first)
        // All four places come up.
        var places = Set<String>()
        var u = HRTFTournament(candidates: six, seed: 3)
        while let trial = u.current, u.answeredCount < 24 {
            places.insert("\(trial.truth.side)\(trial.truth.height)")
            u.answer(l.answer(trial))
        }
        #expect(places.count == 4)
    }

    @Test func aSimulatedListenerFindsTheirHeadInAboutTwentySounds() {
        // One head heard at 90 % per cue, the others at 50 to 65 %, with independent noise: the test should find it in most runs.
        var found = 0, sounds = 0, sure = 0.0
        let runs = 60
        for run in 0..<runs {
            var noise = SimulatedListener(rates: [:], state: UInt64(run) &* 977 &+ 5)
            let preferred = six[run % six.count]
            var rates: [String: Double] = [:]
            for id in six { rates[id] = id == preferred ? 0.9 : 0.5 + 0.15 * noise.uniform() }
            var listener = SimulatedListener(rates: rates, state: UInt64(run) &+ 99)
            var t = HRTFTournament(candidates: six, seed: UInt64(run) &* 31 &+ 7)
            HRTFTournamentTests.drive(&t, &listener)
            #expect(t.isFinished && t.answeredCount <= t.settings.maxTrials && t.answeredCount >= t.settings.minTrials)
            found += t.winner == preferred ? 1 : 0
            sounds += t.answeredCount
            sure += t.confidence ?? 0
        }
        let rate = Double(found) / Double(runs), mean = Double(sounds) / Double(runs)
        print("tournament: found \(found) of \(runs), \(mean) sounds on average, mean confidence \(sure / Double(runs))")
        #expect(rate >= 0.8)
        #expect(mean <= 24 && mean >= 12)
    }

    @Test func aClearListenerStopsEarlyAndTheFinalIsTwoHeads() {
        var rates: [String: Double] = [:]
        for id in six { rates[id] = id == "h3" ? 1.0 : 0.5 }
        var listener = SimulatedListener(rates: rates, state: 42)
        var t = HRTFTournament(candidates: six, seed: 5)
        HRTFTournamentTests.drive(&t, &listener)
        #expect(t.winner == "h3" && (t.confidence ?? 0) >= t.settings.confidenceTarget)
        #expect(t.answeredCount < t.settings.maxTrials)
        #expect(t.standings.first?.set == "h3" && t.standings.first?.inTheRunning == true)
        let record = t.record(date: Date(timeIntervalSince1970: 0))
        #expect(record?.method == .tournament && record?.winner == "h3" && record?.trials == t.answeredCount && record?.candidates == six)
    }

    @Test func takingAnAnswerBackReplaysExactly() {
        var listener = SimulatedListener(rates: ["a": 0.9, "b": 0.6, "c": 0.6], state: 9)
        var t = HRTFTournament(candidates: ["a", "b", "c"], seed: 21)
        for _ in 0..<7 { t.answer(listener.answer(t.current!)) }
        let before = t
        let next = listener.answer(t.current!)
        t.answer(next)
        t.undo()
        #expect(t == before)
        t.answer(next)
        var again = before
        again.answer(next)
        #expect(t == again)
    }

    @Test func edgeCases() {
        let one = HRTFTournament(candidates: ["only"])
        #expect(one.isFinished && one.winner == "only" && one.current == nil && one.trials.isEmpty)
        let none = HRTFTournament(candidates: [])
        #expect(none.isFinished && none.winner == nil && none.record() == nil)
        let duplicated = HRTFTournament(candidates: ["a", "a", "b"])
        #expect(duplicated.candidates == ["a", "b"])
    }

    @Test func listeningOutweighsSize() {
        // A listener who hears the head farthest in size right beats the size prior.
        let ids = ["a", "b", "c"]
        var listener = SimulatedListener(rates: ["a": 0.95, "b": 0.55, "c": 0.55], state: 8)
        var u = HRTFTournament(candidates: ids, anthropometricDistances: [2.5, 0.1, nil], seed: 4)
        HRTFTournamentTests.drive(&u, &listener)
        #expect(u.winner == "a")
    }

    fileprivate static func drive(_ t: inout HRTFTournament, _ l: inout SimulatedListener) { run(&t, &l) }
}

@Suite struct HRTFFitRecordTests {
    @Test func documentsFromBeforeTheRecordStillOpen() throws {
        var settings = RenderSettings()
        settings.hrtfSet = "sadie2_h3.mshrtf"
        var json = try JSONSerialization.jsonObject(with: JSONEncoder().encode(settings)) as! [String: Any]
        json.removeValue(forKey: "hrtfFit")
        let old = try JSONDecoder().decode(RenderSettings.self, from: JSONSerialization.data(withJSONObject: json))
        #expect(old.hrtfSet == "sadie2_h3.mshrtf" && old.hrtfFit == nil)
    }

    @Test func recordsRoundTripAndDecodeLeniently() throws {
        var settings = RenderSettings()
        settings.hrtfSet = "k"
        settings.hrtfFit = HRTFFitRecord(method: .tournament, winner: "k", confidence: 0.91, trials: 19, candidates: ["k", "h"], runnerUp: "h",
                                         date: Date(timeIntervalSince1970: 1_800_000_000))
        let back = try JSONDecoder().decode(RenderSettings.self, from: JSONEncoder().encode(settings))
        #expect(back == settings)
        let minimal = try JSONDecoder().decode(HRTFFitRecord.self, from: Data(#"{"winner":"x"}"#.utf8))
        #expect(minimal.method == .roundRobin && minimal.candidates == ["x"] && minimal.trials == 0 && minimal.confidence == nil)
        let future = try JSONDecoder().decode(HRTFFitRecord.self, from: Data(#"{"method":"neural","winner":"x","trials":3,"extra":1}"#.utf8))
        #expect(future.method == .roundRobin && future.trials == 3)
        #expect(settings.hrtfFit!.summary.contains("91 %") && minimal.summary.contains("from 1 head."))
    }

    @Test func theRoundRobinRecordsItsResultTheSameWay() {
        var fit = HRTFFit(candidates: ["sphere", "ku100"], seed: 3)
        #expect(fit.record() == nil)
        while let t = fit.current { fit.answer(t.set == "ku100" ? t.side : .front) }
        let r = fit.record()
        #expect(r?.method == .roundRobin && r?.winner == "ku100" && r?.trials == 8 && r?.runnerUp == "sphere" && r?.confidence == nil)
    }

    @Test func sphereIdsNameTheirRadius() {
        #expect(HRTFSphereVariant.radius(for: "sphere") == 0.0875)
        #expect(HRTFSphereVariant.radius(for: HRTFSphereVariant.id(radius: 0.08)) == 0.08)
        #expect(HRTFSphereVariant.id(radius: 0.08) == "sphere:0.0800")
        #expect(HRTFSphereVariant.radius(for: "sphere:9") == nil && HRTFSphereVariant.radius(for: "sadie2_h3.mshrtf") == nil)
    }
}
