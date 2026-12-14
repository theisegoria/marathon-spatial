import Foundation
import Testing
@testable import StudioKit

@Suite struct HapticHitTests {
    private let found = [HapticHit(time: 0.10, intensity: 0.9, sharpness: 0.3),
                         HapticHit(time: 0.50, intensity: 0.6, sharpness: 0.5),
                         HapticHit(time: 1.00, intensity: 0.8, sharpness: 0.7)]

    /// A 150 Hz buzz with a hit every half second, as in the pattern tests.
    private func take(seconds: Double = 2) -> HapticTake {
        let rate = 3000.0
        let s = (0..<Int(rate * seconds)).map { n -> Float in
            let t = Double(n) / rate, local = t.truncatingRemainder(dividingBy: 0.5)
            return Float((0.15 + 0.8 * exp(-local / 0.03)) * sin(2 * .pi * 150 * t))
        }
        return HapticTake(sampleRate: rate, sound: s, left: s, right: s, onsets: 0)
    }

    private func transients(_ doc: [String: Any]) -> [(time: Double, intensity: Double)] {
        ((doc["Pattern"] as? [[String: Any]]) ?? []).compactMap { $0["Event"] as? [String: Any] }
            .filter { $0["EventType"] as? String == "HapticTransient" }
            .map { event in
                let params = event["EventParameters"] as? [[String: Any]] ?? []
                let intensity = params.first { $0["ParameterID"] as? String == "HapticIntensity" }?["ParameterValue"] as? Double ?? -1
                return (event["Time"] as? Double ?? -1, intensity)
            }
    }

    @Test func noEditsKeepTheFoundHits() {
        #expect(HapticHitEdits().apply(to: found) == found)
        #expect(HapticHitEdits().isEmpty)
    }

    @Test func addRemoveAndModify() {
        var edits = HapticHitEdits()
        edits.add(HapticHit(time: 0.75, intensity: 1.4, sharpness: -0.2), found: found)
        var hits = edits.apply(to: found)
        #expect(hits.map(\.time) == [0.10, 0.50, 0.75, 1.00])
        #expect(hits[2].intensity == 1 && hits[2].sharpness == 0)  // clamped

        edits.update(HapticHit(time: 0.501, intensity: 0.2, sharpness: 0.9), found: true)
        hits = edits.apply(to: found)
        #expect(hits[1].intensity == 0.2 && hits[1].sharpness == 0.9 && hits.count == 4)

        edits.remove(at: 0.10)
        edits.remove(at: 0.75)  // an added hit is simply forgotten
        hits = edits.apply(to: found)
        #expect(hits.map(\.time) == [0.50, 1.00])
        #expect(edits.added.isEmpty && edits.removed == [0.10])

        // Adding where a found hit was removed brings it back, with the new values.
        edits.add(HapticHit(time: 0.1005, intensity: 0.4, sharpness: 0.4), found: found)
        hits = edits.apply(to: found)
        #expect(hits.map(\.time) == [0.10, 0.50, 1.00])
        #expect(hits[0].intensity == 0.4 && edits.removed.isEmpty && edits.added.isEmpty)

        // Removing a re-weighted found hit forgets the re-weighting too.
        edits.remove(at: 0.5)
        #expect(edits.adjusted.allSatisfy { abs($0.time - 0.5) > HapticHitEdits.tolerance })
        #expect(edits.apply(to: found).map(\.time) == [0.10, 1.00])
    }

    @Test func editsSurviveAConversionThatFindsTheSameHits() {
        var edits = HapticHitEdits()
        edits.remove(at: 0.5)
        let refound = found.map { HapticHit(time: $0.time, intensity: $0.intensity * 0.5, sharpness: $0.sharpness) }
        #expect(edits.apply(to: refound).map(\.time) == [0.10, 1.00])
    }

    @Test func oldProjectsWithoutHitEditsStillOpen() throws {
        let old = #"{"character":"weapon","strength":1.2,"lowEnd":1,"buzz":0.5,"hits":2,"spread":1.6}"#
        let settings = try JSONDecoder().decode(HapticFeelSettings.self, from: Data(old.utf8))
        #expect(settings.character == .weapon && settings.strength == 1.2 && settings.hits == 2)
        #expect(settings.hitEdits.isEmpty)
        // A partial file falls back to the defaults.
        let partial = try JSONDecoder().decode(HapticFeelSettings.self, from: Data(#"{"buzz":0.3}"#.utf8))
        #expect(partial.buzz == 0.3 && partial.strength == 1 && partial.character == .general)
        // Unedited settings leave the key out, so files do not change until a hit is edited.
        let encoded = String(decoding: try JSONEncoder().encode(HapticFeelSettings()), as: UTF8.self)
        #expect(!encoded.contains("hitEdits"))
    }

    @Test func hitEditsRoundTrip() throws {
        var settings = HapticFeelSettings()
        settings.hitEdits.remove(at: 0.5)
        settings.hitEdits.add(HapticHit(time: 0.25, intensity: 0.7, sharpness: 0.2), found: found)
        settings.hitEdits.update(HapticHit(time: 1.0, intensity: 0.3, sharpness: 0.8), found: true)
        let back = try JSONDecoder().decode(HapticFeelSettings.self, from: JSONEncoder().encode(settings))
        #expect(back == settings)
        #expect(back.conversion == HapticFeelSettings())  // hit edits do not change the conversion
    }

    @Test func exportCarriesTheEditedHits() throws {
        let t = take()
        let detected = HapticPattern.analyse(t).transients
        try #require(detected.count == 4)
        var settings = HapticFeelSettings()
        settings.hitEdits.remove(at: detected[1].time)
        settings.hitEdits.add(HapticHit(time: 0.75, intensity: 0.42, sharpness: 0.6), found: detected)
        settings.hitEdits.update(HapticHit(time: detected[0].time, intensity: 0.33, sharpness: 0.1), found: true)
        let hits = settings.hits(for: t)
        #expect(hits.count == 4)

        let exported = transients(HapticPattern.ahap(t, transients: hits))
        #expect(exported.count == 4)
        #expect(exported.contains { abs($0.time - 0.75) < 1e-6 && abs($0.intensity - 0.42) < 1e-6 })
        #expect(!exported.contains { abs($0.time - detected[1].time) < 1e-6 })
        #expect(exported.contains { abs($0.time - detected[0].time) < 1e-6 && abs($0.intensity - 0.33) < 1e-6 })
        // Without edits, the export is what the analysis found.
        #expect(transients(HapticPattern.ahap(t)).count == 4)
        #expect(try JSONSerialization.jsonObject(with: HapticPattern.ahapData(t, transients: hits)) is [String: Any])
    }

    @Test func arrowsStepInTimeOrder() {
        let hits = HapticHitEdits().apply(to: [found[2], found[0], found[1]])  // apply sorts
        #expect(hits.map(\.time) == [0.10, 0.50, 1.00])
        #expect(HapticHit.step(from: nil, in: hits, forward: true)?.time == 0.10)
        #expect(HapticHit.step(from: nil, in: hits, forward: false)?.time == 1.00)
        #expect(HapticHit.step(from: 0.10, in: hits, forward: true)?.time == 0.50)
        #expect(HapticHit.step(from: 0.50, in: hits, forward: true)?.time == 1.00)
        #expect(HapticHit.step(from: 1.00, in: hits, forward: true)?.time == 1.00)  // stays at the end
        #expect(HapticHit.step(from: 0.50, in: hits, forward: false)?.time == 0.10)
        #expect(HapticHit.step(from: 0.10, in: hits, forward: false)?.time == 0.10)
        #expect(HapticHit.step(from: 0.7, in: hits, forward: false)?.time == 0.50)  // from between hits
        #expect(HapticHit.step(from: nil, in: [], forward: true) == nil)
        #expect(HapticHit.nearest(to: 0.52, in: hits, within: 0.03)?.time == 0.50)
        #expect(HapticHit.nearest(to: 0.7, in: hits, within: 0.03) == nil)
    }

    @Test func rulerLabelsAdaptToZoom() {
        #expect(HapticRuler.step(seconds: 12, width: 800) == 1)      // 67 pt a second
        #expect(HapticRuler.step(seconds: 12, width: 3200) == 0.25)  // zoomed in
        #expect(HapticRuler.step(seconds: 12, width: 300) == 5)      // zoomed out
        #expect(HapticRuler.marks(seconds: 2, step: 0.5) == [0, 0.5, 1, 1.5, 2])
        #expect(HapticRuler.label(2, step: 1).hasSuffix(" s"))
    }
}
