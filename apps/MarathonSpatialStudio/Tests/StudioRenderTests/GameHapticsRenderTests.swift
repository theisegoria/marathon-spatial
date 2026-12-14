import Foundation
import StudioKit
import StudioRender
import Testing

// The game host's haptics settings through the library, in memory. These pin the wiring (each control reaches the field it names,
// and the library reads it as documented); they say nothing about how anything feels or sounds.

@Test func gripCurveIsUnityAt250HzAndFlatWithoutWeighting() throws {
    let curve = try GameHapticsRender.gripCurve(SimulationGripSettings(), points: 201)
    let near250 = curve.min { abs($0.hz - 250) < abs($1.hz - 250) }!
    #expect(abs(near250.driveDB) < 0.5)
    #expect(curve.contains { $0.driveDB > 1 })  // the equal-felt curve lifts frequencies away from 250 Hz
    var flat = SimulationGripSettings()
    flat.weighting = 0
    #expect(try GameHapticsRender.gripCurve(flat).allSatisfy { abs($0.driveDB) < 0.01 })
    var capped = SimulationGripSettings()
    capped.maxBoostDB = 3
    #expect(try GameHapticsRender.gripCurve(capped).allSatisfy { $0.driveDB <= 3.01 })
}

@Test func gripImpactFollowsPanAndImpulse() throws {
    let s = SimulationGripSettings()
    let soft = try GameHapticsRender.gripImpact(s, impulseNs: 0.2, contactSeconds: 0.001, bodyHz: 160, pan: -0.5)
    let hard = try GameHapticsRender.gripImpact(s, impulseNs: 10, contactSeconds: 0.001, bodyHz: 160, pan: -0.5)
    #expect(hard.peak > soft.peak)
    #expect(hard.balance < 0)  // panned left
    var louder = s
    louder.fullScale = 1
    #expect(try GameHapticsRender.gripImpact(louder, impulseNs: 10, contactSeconds: 0.001, bodyHz: 160).peak
            > GameHapticsRender.gripImpact(s, impulseNs: 10, contactSeconds: 0.001, bodyHz: 160).peak)
}

@Test func precursorOverridesReachTheParams() throws {
    var s = PrecursorSettings()
    s.material = .timber
    let defaults = try GameHapticsRender.defaults(.timber)
    #expect(try GameHapticsRender.resolve(s) == defaults)
    s.felicity = 0.25
    var groan = PrecursorVoiceOverride()
    groan.onset = 0.42
    groan.synthesised = false
    s.setVoice(.groan, groan)
    let r = try GameHapticsRender.resolve(s)
    #expect(abs(r.felicity - 0.25) < 1e-6)
    #expect(abs(r.voices[PrecursorVoice.groan.rawValue].onset - 0.42) < 1e-6)
    #expect(!r.voices[PrecursorVoice.groan.rawValue].synthesised)
    #expect(r.voices[PrecursorVoice.creak.rawValue] == defaults.voices[PrecursorVoice.creak.rawValue])
}

@Test func precursorUrgencyRisesWithLoad() throws {
    var s = PrecursorSettings()
    s.material = .steel
    let curve = try GameHapticsRender.urgencyCurve(s)
    #expect(curve.first!.urgency <= 1e-6)  // silent with no load
    #expect(curve.last!.urgency > 0.3)
    #expect(zip(curve, curve.dropFirst()).allSatisfy { $1.urgency >= $0.urgency - 1e-6 })  // nondecreasing, as the header promises
    s.preview.utilisation = 1.0
    let e = try GameHapticsRender.expect(s)
    #expect(e.rateHz.count == PrecursorVoice.allCases.count)
    #expect(e.rateHz.contains { $0 > 0 })
}

@Test func radioBandFollowsItsEdges() throws {
    var r = RadioVoiceSettings()
    let response = try GameHapticsRender.radioResponse(r, points: 97)
    func db(_ hz: Double, _ curve: [(hz: Double, db: Double)]) -> Double { curve.min { abs($0.hz - hz) < abs($1.hz - hz) }!.db }
    #expect(db(1000, response) > db(100, response) + 12)
    #expect(db(1000, response) > db(10000, response) + 12)
    r.highHz = 6000
    let wider = try GameHapticsRender.radioResponse(r, points: 97)
    #expect(db(5000, wider) > db(5000, response) + 6)
    let mono = (0..<4800).map { Float(sin(2 * Double.pi * 1000 * Double($0) / 48000)) * 0.5 }
    let voiced = try GameHapticsRender.radioVoice(mono, sampleRate: 48000, r)
    #expect(voiced.count == mono.count)
    #expect(voiced.contains { $0 != 0 })
}

@Test func mixRestingGainsMatchTheDocument() throws {
    var m = HapticMixSettings()
    #expect(try GameHapticsRender.restingGains(m).values.allSatisfy { abs($0 - 1) < 1e-4 })
    var weapons = HapticBusSetting()
    weapons.volumeDB = -6
    m.setBus(.weapons, weapons)
    var ambience = HapticBusSetting()
    ambience.muted = true
    m.setBus(.ambience, ambience)
    let gains = try GameHapticsRender.restingGains(m)
    for bus in HapticBus.allCases { #expect(abs(gains[bus]! - m.restingGain(bus)) < 1e-4, "\(bus)") }
}

@Test func duckPreviewShowsTheDefaultRulesAndThePriorityDuck() throws {
    var m = HapticMixSettings()
    let ducks = try GameHapticsRender.duckWhilePlaying(m, source: .weapons)
    #expect(abs(ducks[.ambience]! + 6) < 0.1)  // weapons pull ambience -6 dB
    #expect(abs(ducks[.contacts]! + 3) < 0.1)
    #expect(abs(ducks[.cues]!) < 0.01)
    m.priorityDuckDB = -12
    let withPriority = try GameHapticsRender.duckWhilePlaying(m, source: .weapons)
    #expect(withPriority[.ambience]! <= -11.9)  // the deepest duck wins
    #expect(abs(withPriority[.cues]!) < 0.01)  // higher priority than weapons
}

@Test func mixScalesThePreviewTake() throws {
    var s = HapticFeelSettings()
    s.character = .weapon
    let take = HapticTake(sampleRate: 48000, sound: [0, 0], left: [0.5, -0.5], right: [0.25, 0], onsets: 0)
    #expect(try GameHapticsRender.applyMix(s, to: take) == take)
    var m = HapticMixSettings()
    var weapons = HapticBusSetting()
    weapons.muted = true
    m.setBus(.weapons, weapons)
    s.hapticMix = m
    let silent = try GameHapticsRender.applyMix(s, to: take)
    #expect(silent.left.allSatisfy { $0 == 0 } && silent.right.allSatisfy { $0 == 0 })
}
