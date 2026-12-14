import Foundation

// The game-side haptics and pad-speaker settings a project carries for its host: simulation grips, failure precursors, the pad
// speaker as a diegetic source and the haptic mix buses. Each is optional on HapticFeelSettings: nil means the library's own
// default (off where the feature has an off), nothing is written until a value is changed, and documents from before a field
// existed open unchanged. Every value is a presentation default for a feel pass, not a measurement.

// MARK: - Simulation grips (ms_contact_haptics_config)

/// What the grip actuator's drive sets: acceleration (a voice coil above its resonance) or displacement (below it).
public enum GripDriveDomain: String, Codable, Hashable, Sendable, CaseIterable, Identifiable {
    case acceleration, displacement
    public var id: String { rawValue }
    public var title: String {
        switch self {
        case .acceleration: "Acceleration"
        case .displacement: "Displacement"
        }
    }
}

/// Vibration synthesised from simulated contacts (impacts, scrapes, rolls) rather than converted from their sound.
/// Present means on. Defaults are ms_contact_haptics_config_default's.
public struct SimulationGripSettings: Codable, Hashable, Sendable {
    /// 0 drives every frequency alike; 1 applies the whole equal-felt curve.
    public var weighting = 1.0
    public var driveDomain = GripDriveDomain.acceleration
    /// The most the equal-felt curve may raise a component over 250 Hz, 0 to 24 dB.
    public var maxBoostDB = 12.0
    /// Nothing is synthesised above this, 100 to 1000 Hz.
    public var bandTopHz = 500.0
    /// Output amplitude of full strength at 250 Hz, 0.05 to 1.
    public var fullScale = 0.5
    /// A panned contact: the quiet hand keeps this share, 0 to 1.
    public var farHandFloor = 0.12
    public init() {}

    public static let weightingRange = 0.0...1.0
    public static let maxBoostRange = 0.0...24.0
    public static let bandTopRange = 100.0...1000.0
    public static let fullScaleRange = 0.05...1.0
    public static let farHandFloorRange = 0.0...1.0

    private enum CodingKeys: String, CodingKey { case weighting, driveDomain, maxBoostDB, bandTopHz, fullScale, farHandFloor }

    public init(from decoder: any Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        let d = SimulationGripSettings()
        weighting = clamp(try c.decodeIfPresent(Double.self, forKey: .weighting) ?? d.weighting, Self.weightingRange)
        driveDomain = (try? c.decodeIfPresent(GripDriveDomain.self, forKey: .driveDomain)) ?? d.driveDomain
        maxBoostDB = clamp(try c.decodeIfPresent(Double.self, forKey: .maxBoostDB) ?? d.maxBoostDB, Self.maxBoostRange)
        bandTopHz = clamp(try c.decodeIfPresent(Double.self, forKey: .bandTopHz) ?? d.bandTopHz, Self.bandTopRange)
        fullScale = clamp(try c.decodeIfPresent(Double.self, forKey: .fullScale) ?? d.fullScale, Self.fullScaleRange)
        farHandFloor = clamp(try c.decodeIfPresent(Double.self, forKey: .farHandFloor) ?? d.farHandFloor, Self.farHandFloorRange)
    }
}

// MARK: - Failure precursors (ms_precursor_params)

/// The materials the precursor model knows, in ms_precursor_material order.
public enum PrecursorMaterial: Int, Codable, Hashable, Sendable, CaseIterable, Identifiable {
    case timber = 0, steel, aluminium, concrete, masonry, steelCable, fibreRope, chain, glass
    public var id: Int { rawValue }
    public var title: String {
        switch self {
        case .timber: "Timber"
        case .steel: "Steel"
        case .aluminium: "Aluminium"
        case .concrete: "Concrete"
        case .masonry: "Masonry"
        case .steelCable: "Steel cable"
        case .fibreRope: "Fibre rope"
        case .chain: "Chain"
        case .glass: "Glass"
        }
    }
}

/// The five warning voices, in ms_precursor_voice order (failure itself is not a warning).
public enum PrecursorVoice: Int, Codable, Hashable, Sendable, CaseIterable, Identifiable {
    case creak = 0, ping, groan, crackle, fibreSnap
    public var id: Int { rawValue }
    public var title: String {
        switch self {
        case .creak: "Creak"
        case .ping: "Ping"
        case .groan: "Groan"
        case .crackle: "Crackle"
        case .fibreSnap: "Fibre snap"
        }
    }
    public var summary: String {
        switch self {
        case .creak: "Stick-slip: a pulse train through the part's resonance."
        case .ping: "Metal yielding, a bolt or wire slipping: a short ring."
        case .groan: "The loaded member's own low mode, gliding with the load."
        case .crackle: "Brittle micro-cracking: clusters of tiny clicks."
        case .fibreSnap: "A fibre or yarn parting: a sharp crack with a short zing."
        }
    }
}

/// One voice's rule. Every field nil keeps the material's default.
public struct PrecursorVoiceOverride: Codable, Hashable, Sendable {
    public var weight: Double?
    public var onset: Double?
    public var maxRateHz: Double?
    public var slipShare: Double?
    public var yieldShare: Double?
    public var durationSeconds: Double?
    /// False renders only the vibration for this voice (the host plays a recording instead). Nil keeps the default.
    public var synthesised: Bool?
    public init() {}
    public var isEmpty: Bool { self == PrecursorVoiceOverride() }

    public static let weightRange = 0.0...4.0
    public static let onsetRange = 0.0...0.99
    public static let maxRateRange = 0.0...200.0
    public static let shareRange = 0.0...4.0
    public static let durationRange = 0.002...2.0
}

/// A load to preview the warning against. Not sent to the host; it only drives the meters.
public struct PrecursorPreviewLoad: Codable, Hashable, Sendable {
    /// Load over capacity, 0 to 1.2.
    public var utilisation = 0.8
    /// Utilisation rise per second.
    public var risePerSecond = 0.2
    /// Yielded, cracked or torn share, 0 to 1.
    public var yielded = 0.0
    public var slipMetresPerSecond = 0.0
    public var compression = false
    public init() {}
}

/// Sound and grip warnings before a structure gives way. Present means on for the host; nil fields keep the material's default
/// (ms_precursor_params_default).
public struct PrecursorSettings: Codable, Hashable, Sendable {
    public var material = PrecursorMaterial.steel
    public var holdShare: Double?
    public var felicity: Double?
    public var memberFrequencyHz: Double?
    public var bodyFrequencyHz: Double?
    public var audioGain: Double?
    public var hapticGain: Double?
    /// Keyed by PrecursorVoice raw value as a string, so the file reads plainly. Only edited voices are written.
    public var voices: [String: PrecursorVoiceOverride] = [:]
    public var preview = PrecursorPreviewLoad()
    public init() {}

    public static let shareRange = 0.0...1.0
    public static let frequencyRange = 5.0...8000.0
    public static let gainRange = 0.0...4.0

    public func voice(_ v: PrecursorVoice) -> PrecursorVoiceOverride { voices[String(v.rawValue)] ?? PrecursorVoiceOverride() }
    public mutating func setVoice(_ v: PrecursorVoice, _ o: PrecursorVoiceOverride) {
        voices[String(v.rawValue)] = o.isEmpty ? nil : o
    }

    /// Back to the material's defaults, keeping the material and the preview load.
    public var resetToMaterial: PrecursorSettings {
        var s = PrecursorSettings()
        s.material = material
        s.preview = preview
        return s
    }
    public var hasOverrides: Bool { self != resetToMaterial }

    private enum CodingKeys: String, CodingKey {
        case material, holdShare, felicity, memberFrequencyHz, bodyFrequencyHz, audioGain, hapticGain, voices, preview
    }

    public init(from decoder: any Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        material = (try? c.decodeIfPresent(PrecursorMaterial.self, forKey: .material)) ?? .steel
        holdShare = try c.decodeIfPresent(Double.self, forKey: .holdShare)
        felicity = try c.decodeIfPresent(Double.self, forKey: .felicity)
        memberFrequencyHz = try c.decodeIfPresent(Double.self, forKey: .memberFrequencyHz)
        bodyFrequencyHz = try c.decodeIfPresent(Double.self, forKey: .bodyFrequencyHz)
        audioGain = try c.decodeIfPresent(Double.self, forKey: .audioGain)
        hapticGain = try c.decodeIfPresent(Double.self, forKey: .hapticGain)
        voices = (try c.decodeIfPresent([String: PrecursorVoiceOverride].self, forKey: .voices) ?? [:])
            .filter { key, value in Int(key).flatMap(PrecursorVoice.init(rawValue:)) != nil && !value.isEmpty }
        preview = try c.decodeIfPresent(PrecursorPreviewLoad.self, forKey: .preview) ?? PrecursorPreviewLoad()
    }

    public func encode(to encoder: any Encoder) throws {
        var c = encoder.container(keyedBy: CodingKeys.self)
        try c.encode(material, forKey: .material)
        try c.encodeIfPresent(holdShare, forKey: .holdShare)
        try c.encodeIfPresent(felicity, forKey: .felicity)
        try c.encodeIfPresent(memberFrequencyHz, forKey: .memberFrequencyHz)
        try c.encodeIfPresent(bodyFrequencyHz, forKey: .bodyFrequencyHz)
        try c.encodeIfPresent(audioGain, forKey: .audioGain)
        try c.encodeIfPresent(hapticGain, forKey: .hapticGain)
        if !voices.isEmpty { try c.encode(voices, forKey: .voices) }
        try c.encode(preview, forKey: .preview)
    }
}

// MARK: - Pad speaker as a diegetic source (ms_radio_params and the hand)

/// The radio effect on radio and comms voices. Defaults are ms_radio_params_default's.
public struct RadioVoiceSettings: Codable, Hashable, Sendable {
    public var lowHz = 300.0
    public var highHz = 3000.0
    public var drive = 3.0
    public var distortion = 0.3
    public var hissDB = -46.0
    public var squelchDB = -16.0
    public var squelchOpenMs = 40.0
    public var squelchCloseMs = 110.0
    public var outputGain = 1.0
    public var seed: UInt32 = 1
    public init() {}

    public static let lowRange = 50.0...1000.0
    public static let highRange = 1500.0...8000.0
    public static let driveRange = 1.0...20.0
    public static let shareRange = 0.0...1.0
    public static let noiseRange = -120.0...0.0
    public static let burstRange = 0.0...500.0
    public static let gainRange = 0.0...4.0

    private enum CodingKeys: String, CodingKey {
        case lowHz, highHz, drive, distortion, hissDB, squelchDB, squelchOpenMs, squelchCloseMs, outputGain, seed
    }

    public init(from decoder: any Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        let d = RadioVoiceSettings()
        lowHz = clamp(try c.decodeIfPresent(Double.self, forKey: .lowHz) ?? d.lowHz, Self.lowRange)
        highHz = clamp(try c.decodeIfPresent(Double.self, forKey: .highHz) ?? d.highHz, Self.highRange)
        drive = clamp(try c.decodeIfPresent(Double.self, forKey: .drive) ?? d.drive, Self.driveRange)
        distortion = clamp(try c.decodeIfPresent(Double.self, forKey: .distortion) ?? d.distortion, Self.shareRange)
        hissDB = clamp(try c.decodeIfPresent(Double.self, forKey: .hissDB) ?? d.hissDB, Self.noiseRange)
        squelchDB = clamp(try c.decodeIfPresent(Double.self, forKey: .squelchDB) ?? d.squelchDB, Self.noiseRange)
        squelchOpenMs = clamp(try c.decodeIfPresent(Double.self, forKey: .squelchOpenMs) ?? d.squelchOpenMs, Self.burstRange)
        squelchCloseMs = clamp(try c.decodeIfPresent(Double.self, forKey: .squelchCloseMs) ?? d.squelchCloseMs, Self.burstRange)
        outputGain = clamp(try c.decodeIfPresent(Double.self, forKey: .outputGain) ?? d.outputGain, Self.gainRange)
        seed = try c.decodeIfPresent(UInt32.self, forKey: .seed) ?? d.seed
    }
}

/// Device sounds (radio, scanner, weapon mechanics, pickups) played from the controller's own speaker, at the hand. Only on two
/// speakers: on headphones the host folds every pad cue back into the main mix. Present means on.
public struct PadSpeakerSettings: Codable, Hashable, Sendable {
    /// Where a pad rests relative to the eye when nothing is held, metres.
    public var handForward = 0.38
    public var handDown = 0.40
    public var handRight = 0.10
    public var radio = RadioVoiceSettings()
    public init() {}

    public static let offsetRange = -1.0...1.0

    private enum CodingKeys: String, CodingKey { case handForward, handDown, handRight, radio }

    public init(from decoder: any Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        let d = PadSpeakerSettings()
        handForward = clamp(try c.decodeIfPresent(Double.self, forKey: .handForward) ?? d.handForward, Self.offsetRange)
        handDown = clamp(try c.decodeIfPresent(Double.self, forKey: .handDown) ?? d.handDown, Self.offsetRange)
        handRight = clamp(try c.decodeIfPresent(Double.self, forKey: .handRight) ?? d.handRight, Self.offsetRange)
        radio = try c.decodeIfPresent(RadioVoiceSettings.self, forKey: .radio) ?? d.radio
    }
}

extension OutputMode {
    /// The pad speaker sounds only when the main output is two speakers.
    public var allowsPadSpeaker: Bool { self == .stereo || self == .speakers3D }
}

// MARK: - Haptic mix buses (ms_haptic_mix_graph)

/// The default graph's six buses, in ms_haptic_default_bus order.
public enum HapticBus: Int, Codable, Hashable, Sendable, CaseIterable, Identifiable {
    case cues = 0, weapons, impacts, contacts, ambience, interface
    public var id: Int { rawValue }
    /// The library's bus name.
    public var name: String { String(describing: self) }
    public var title: String {
        switch self {
        case .cues: "Cues"
        case .weapons: "Weapons"
        case .impacts: "Impacts"
        case .contacts: "Contacts"
        case .ambience: "Ambience"
        case .interface: "Interface"
        }
    }
    public var summary: String {
        switch self {
        case .cues: "Must-feel cues: damage, vitals, a threat's direction."
        case .weapons: "Firing, recoil and reloads."
        case .impacts: "Explosions and big hits."
        case .contacts: "Simulation contacts, footsteps, mechanisms."
        case .ambience: "Rumble beds and environment texture."
        case .interface: "Menus and confirmations."
        }
    }
    public var defaultPriority: Int {
        switch self {
        case .cues: 250
        case .weapons: 200
        case .impacts: 180
        case .contacts: 100
        case .ambience: 40
        case .interface: 120
        }
    }
    public var symbol: String {
        switch self {
        case .cues: "exclamationmark.triangle"
        case .weapons: "scope"
        case .impacts: "burst"
        case .contacts: "hand.point.up.left"
        case .ambience: "water.waves"
        case .interface: "square.grid.2x2"
        }
    }
}

extension HapticCharacter {
    /// The bus a sound of this character plays on in the game's mix; nil for a character the mix never hears (voice).
    public var bus: HapticBus? {
        switch self {
        case .general, .impact, .footstep: .contacts
        case .weapon: .weapons
        case .explosion: .impacts
        case .ambience, .music: .ambience
        case .voice: nil
        }
    }
}

/// One bus's edits. Nil fields keep the default graph's.
public struct HapticBusSetting: Codable, Hashable, Sendable {
    public var volumeDB: Double?
    public var muted: Bool?
    public var priority: Int?
    public init() {}
    public var isEmpty: Bool { self == HapticBusSetting() }
    public static let volumeRange = -60.0...12.0
    public static let priorityRange = 0...255
}

/// The game's haptic mix: per-bus volume, mute and priority, and the priority duck. Present means the project carries edits;
/// nil is the library's default graph.
public struct HapticMixSettings: Codable, Hashable, Sendable {
    /// Keyed by the library's bus name. Only edited buses are written.
    public var buses: [String: HapticBusSetting] = [:]
    /// A bus at or above the threshold ducks every lower-priority bus by this much, -24 to 0 dB. 0 is off.
    public var priorityDuckDB = 0.0
    public var priorityThresholdDB = -40.0
    public init() {}

    public static let duckRange = -24.0...0.0
    public static let thresholdRange = -60.0...0.0

    public func bus(_ b: HapticBus) -> HapticBusSetting { buses[b.name] ?? HapticBusSetting() }
    public mutating func setBus(_ b: HapticBus, _ s: HapticBusSetting) { buses[b.name] = s.isEmpty ? nil : s }
    public func volumeDB(_ b: HapticBus) -> Double { bus(b).volumeDB ?? 0 }
    public func isMuted(_ b: HapticBus) -> Bool { bus(b).muted ?? false }
    public func priority(_ b: HapticBus) -> Int { bus(b).priority ?? b.defaultPriority }

    /// The linear gain a bus gets at rest (no ducks engaged): its volume, or silence when muted. The library agrees
    /// (StudioRender checks it through ms_haptic_mix_update).
    public func restingGain(_ b: HapticBus) -> Double {
        if isMuted(b) { return 0 }
        let db = volumeDB(b)
        return db <= -96 ? 0 : pow(10, db / 20)
    }

    public var isDefault: Bool { self == HapticMixSettings() }

    private enum CodingKeys: String, CodingKey { case buses, priorityDuckDB, priorityThresholdDB }

    public init(from decoder: any Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        let names = Set(HapticBus.allCases.map(\.name))
        buses = (try c.decodeIfPresent([String: HapticBusSetting].self, forKey: .buses) ?? [:])
            .filter { names.contains($0.key) && !$0.value.isEmpty }
        priorityDuckDB = clamp(try c.decodeIfPresent(Double.self, forKey: .priorityDuckDB) ?? 0, Self.duckRange)
        priorityThresholdDB = clamp(try c.decodeIfPresent(Double.self, forKey: .priorityThresholdDB) ?? -40, Self.thresholdRange)
    }

    public func encode(to encoder: any Encoder) throws {
        var c = encoder.container(keyedBy: CodingKeys.self)
        if !buses.isEmpty { try c.encode(buses, forKey: .buses) }
        try c.encode(priorityDuckDB, forKey: .priorityDuckDB)
        try c.encode(priorityThresholdDB, forKey: .priorityThresholdDB)
    }
}

extension HapticFeelSettings {
    /// The level the project's sound reaches the hands at through the haptic mix: its character's bus at rest. 1 without edits.
    public var mixGain: Double {
        guard let mix = hapticMix else { return 1 }
        guard let bus = character.bus else { return 1 }
        return mix.restingGain(bus)
    }
}

@inline(__always) func clamp<T: Comparable>(_ value: T, _ range: ClosedRange<T>) -> T { min(range.upperBound, max(range.lowerBound, value)) }
