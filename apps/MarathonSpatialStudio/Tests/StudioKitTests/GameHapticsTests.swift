import Foundation
import StudioKit
import Testing

// The game host's haptics settings in the document: older files open unchanged, nothing is written until a value changes, and
// values out of range are clamped on the way in.

private func roundTrip(_ s: HapticFeelSettings) throws -> (HapticFeelSettings, String) {
    let encoder = JSONEncoder()
    encoder.outputFormatting = [.sortedKeys]
    let data = try encoder.encode(s)
    return (try JSONDecoder().decode(HapticFeelSettings.self, from: data), String(decoding: data, as: UTF8.self))
}

@Test func olderHapticsOpenWithEveryHostFeatureOff() throws {
    let json = #"{"character":"impact","strength":1.2,"lowEnd":1,"buzz":1,"hits":1,"spread":1.6}"#
    let s = try JSONDecoder().decode(HapticFeelSettings.self, from: Data(json.utf8))
    #expect(s.character == .impact)
    #expect(s.simulationGrips == nil)
    #expect(s.failurePrecursors == nil)
    #expect(s.padSpeaker == nil)
    #expect(s.hapticMix == nil)
}

@Test func untouchedHostFeaturesAreNotWritten() throws {
    var s = HapticFeelSettings()
    s.hapticMix = HapticMixSettings()  // turned on, nothing edited: still the default graph
    let (_, json) = try roundTrip(s)
    for key in ["simulationGrips", "failurePrecursors", "padSpeaker", "hapticMix"] { #expect(!json.contains(key)) }
}

@Test func hostFeaturesRoundTrip() throws {
    var s = HapticFeelSettings()
    var grips = SimulationGripSettings()
    grips.weighting = 0.4
    grips.driveDomain = .displacement
    grips.bandTopHz = 320
    s.simulationGrips = grips
    var pre = PrecursorSettings()
    pre.material = .timber
    pre.felicity = 0.5
    var creak = PrecursorVoiceOverride()
    creak.onset = 0.3
    creak.synthesised = false
    pre.setVoice(.creak, creak)
    pre.preview.utilisation = 1.05
    s.failurePrecursors = pre
    var pad = PadSpeakerSettings()
    pad.handRight = -0.1
    pad.radio.highHz = 2400
    s.padSpeaker = pad
    var mix = HapticMixSettings()
    var weapons = HapticBusSetting()
    weapons.volumeDB = -6
    mix.setBus(.weapons, weapons)
    var ambience = HapticBusSetting()
    ambience.muted = true
    mix.setBus(.ambience, ambience)
    mix.priorityDuckDB = -6
    s.hapticMix = mix
    let (back, json) = try roundTrip(s)
    #expect(back == s)
    #expect(json.contains(#""weapons""#) && !json.contains(#""cues""#))  // only edited buses
    #expect(back.failurePrecursors?.voice(.creak).onset == 0.3)
    #expect(back.failurePrecursors?.voice(.ping).isEmpty == true)
}

@Test func outOfRangeHostValuesAreClamped() throws {
    let json = #"""
    {"character":"general","simulationGrips":{"weighting":3,"bandTopHz":5},
     "padSpeaker":{"handForward":9,"radio":{"drive":100,"distortion":-1}},
     "hapticMix":{"buses":{"weapons":{"volumeDB":-3},"nonsense":{"volumeDB":1}},"priorityDuckDB":-90},
     "failurePrecursors":{"material":42,"voices":{"7":{"weight":2},"1":{"weight":2}}}}
    """#
    let s = try JSONDecoder().decode(HapticFeelSettings.self, from: Data(json.utf8))
    #expect(s.simulationGrips?.weighting == 1)
    #expect(s.simulationGrips?.bandTopHz == 100)
    #expect(s.padSpeaker?.handForward == 1)
    #expect(s.padSpeaker?.radio.drive == 20)
    #expect(s.padSpeaker?.radio.distortion == 0)
    #expect(s.hapticMix?.buses.keys.sorted() == ["weapons"])
    #expect(s.hapticMix?.priorityDuckDB == -24)
    #expect(s.failurePrecursors?.material == .steel)  // an unknown material falls back
    #expect(s.failurePrecursors?.voices.keys.sorted() == ["1"])  // an unknown voice is dropped
}

@Test func padSpeakerAppliesOnlyOnSpeakers() {
    #expect(OutputMode.stereo.allowsPadSpeaker)
    #expect(OutputMode.speakers3D.allowsPadSpeaker)
    #expect(!OutputMode.binaural.allowsPadSpeaker)
    #expect(!OutputMode.appleSpatial.allowsPadSpeaker)
}

@Test func mixGainFollowsTheCharactersBus() {
    var s = HapticFeelSettings()
    s.character = .weapon
    #expect(s.mixGain == 1)
    var mix = HapticMixSettings()
    var weapons = HapticBusSetting()
    weapons.volumeDB = -6
    mix.setBus(.weapons, weapons)
    s.hapticMix = mix
    #expect(abs(s.mixGain - pow(10, -6.0 / 20)) < 1e-12)
    s.character = .footstep  // contacts: untouched
    #expect(s.mixGain == 1)
    var contacts = HapticBusSetting()
    contacts.muted = true
    s.hapticMix?.setBus(.contacts, contacts)
    #expect(s.mixGain == 0)
    s.character = .voice
    #expect(s.mixGain == 1)
}

@Test func hostOnlySettingsDoNotConvertAgainAndSurviveReset() {
    var s = HapticFeelSettings()
    s.strength = 1.7
    s.simulationGrips = SimulationGripSettings()
    s.failurePrecursors = PrecursorSettings()
    s.padSpeaker = PadSpeakerSettings()
    #expect(s.conversion == { var c = s; c.simulationGrips = nil; c.failurePrecursors = nil; c.padSpeaker = nil; return c }())
    var mixed = s
    mixed.hapticMix = HapticMixSettings()
    mixed.hapticMix?.priorityDuckDB = -3
    #expect(mixed.conversion != s.conversion)  // the mix does change the take
    let reset = HapticFeelSettings().keepingHostSettings(of: s)
    #expect(reset.strength == 1)
    #expect(reset.simulationGrips != nil && reset.failurePrecursors != nil && reset.padSpeaker != nil)
}

@Test func precursorResetKeepsMaterialAndPreview() {
    var p = PrecursorSettings()
    p.material = .glass
    p.preview.utilisation = 1.1
    #expect(!p.hasOverrides)
    p.hapticGain = 2
    var ping = PrecursorVoiceOverride()
    ping.weight = 3
    p.setVoice(.ping, ping)
    #expect(p.hasOverrides)
    let r = p.resetToMaterial
    #expect(r.material == .glass && r.preview.utilisation == 1.1 && r.hapticGain == nil && r.voices.isEmpty)
    p.setVoice(.ping, PrecursorVoiceOverride())
    #expect(p.voices.isEmpty)
}
