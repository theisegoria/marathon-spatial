import Foundation

/// What kind of sound is being turned into vibration. Each has its own balance of low end, buzz and hits.
public enum HapticCharacter: String, Codable, Hashable, Sendable, CaseIterable, Identifiable {
    case general, weapon, explosion, impact, footstep, ambience, music, voice
    public var id: String { rawValue }
    public var title: String {
        switch self {
        case .general: "General"
        case .weapon: "Weapon"
        case .explosion: "Explosion"
        case .impact: "Impact"
        case .footstep: "Footstep"
        case .ambience: "Ambience"
        case .music: "Music"
        case .voice: "Voice"
        }
    }
    public var summary: String {
        switch self {
        case .general: "An even mix of low end, buzz and hits."
        case .weapon: "Sharp hits first, with a short tail."
        case .explosion: "Heavy low end and a long, low rumble."
        case .impact: "Keeps the ring of the material that was struck."
        case .footstep: "Light taps, little else."
        case .ambience: "A quiet floor of low movement, no hits."
        case .music: "Bass and beats, lightly."
        case .voice: "Silent: speech should not shake the hands."
        }
    }
}

/// How a project's sound becomes vibration for two hands. The multipliers scale the character's own values.
public struct HapticFeelSettings: Codable, Hashable, Sendable {
    public var character = HapticCharacter.general
    public var strength = 1.0
    public var lowEnd = 1.0
    public var buzz = 1.0
    public var hits = 1.0
    /// How far a sound to one side leans into that hand. 0 keeps both hands equal.
    public var spread = 1.6
    /// Hits removed, re-weighted or added by hand in the Haptics workspace. Empty, and left out of the file, until edited.
    public var hitEdits = HapticHitEdits()
    /// The grips' bass follows what the listener's speakers already deliver. Nil is off, and older documents have none.
    public var bassHandoff: BassHandoff?
    /// For the game host: contacts synthesised as vibration (frontier D2). Nil is off; absent in older documents.
    public var simulationGrips: SimulationGripSettings?
    /// For the game host: warnings before a structure fails (frontier D5). Nil is off; absent in older documents.
    public var failurePrecursors: PrecursorSettings?
    /// For the game host: device sounds from the pad's speaker, at the hand, on two speakers only (frontier D6). Nil is off.
    public var padSpeaker: PadSpeakerSettings?
    /// For the game host and this preview: the haptic mix buses (frontier D7). Nil is the library's default graph.
    public var hapticMix: HapticMixSettings?
    public init() {}

    private enum CodingKeys: String, CodingKey {
        case character, strength, lowEnd, buzz, hits, spread, hitEdits, bassHandoff, simulationGrips, failurePrecursors, padSpeaker, hapticMix
    }

    /// Every field optional, so projects saved before a field existed (hit edits, for one) still open.
    public init(from decoder: any Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        let d = HapticFeelSettings()
        character = try c.decodeIfPresent(HapticCharacter.self, forKey: .character) ?? d.character
        strength = try c.decodeIfPresent(Double.self, forKey: .strength) ?? d.strength
        lowEnd = try c.decodeIfPresent(Double.self, forKey: .lowEnd) ?? d.lowEnd
        buzz = try c.decodeIfPresent(Double.self, forKey: .buzz) ?? d.buzz
        hits = try c.decodeIfPresent(Double.self, forKey: .hits) ?? d.hits
        spread = try c.decodeIfPresent(Double.self, forKey: .spread) ?? d.spread
        hitEdits = try c.decodeIfPresent(HapticHitEdits.self, forKey: .hitEdits) ?? d.hitEdits
        bassHandoff = try c.decodeIfPresent(BassHandoff.self, forKey: .bassHandoff)
        simulationGrips = try c.decodeIfPresent(SimulationGripSettings.self, forKey: .simulationGrips)
        failurePrecursors = try c.decodeIfPresent(PrecursorSettings.self, forKey: .failurePrecursors)
        padSpeaker = try c.decodeIfPresent(PadSpeakerSettings.self, forKey: .padSpeaker)
        hapticMix = try c.decodeIfPresent(HapticMixSettings.self, forKey: .hapticMix)
    }

    public func encode(to encoder: any Encoder) throws {
        var c = encoder.container(keyedBy: CodingKeys.self)
        try c.encode(character, forKey: .character)
        try c.encode(strength, forKey: .strength)
        try c.encode(lowEnd, forKey: .lowEnd)
        try c.encode(buzz, forKey: .buzz)
        try c.encode(hits, forKey: .hits)
        try c.encode(spread, forKey: .spread)
        if !hitEdits.isEmpty { try c.encode(hitEdits, forKey: .hitEdits) }
        try c.encodeIfPresent(bassHandoff, forKey: .bassHandoff)
        try c.encodeIfPresent(simulationGrips, forKey: .simulationGrips)
        try c.encodeIfPresent(failurePrecursors, forKey: .failurePrecursors)
        try c.encodeIfPresent(padSpeaker, forKey: .padSpeaker)
        if let hapticMix, !hapticMix.isDefault { try c.encode(hapticMix, forKey: .hapticMix) }
    }
}

/// Bass handoff, as the game's haptic mix does it: on headphones the grips carry the whole body-felt band (30 to 120 Hz); on
/// speakers only the part the speakers cannot play; with a subwoofer, a floor. Above the split, texture and hits stay.
public struct BassHandoff: Codable, Hashable, Sendable {
    /// 2.0: the computer's own speakers (assumed to stop near 160 Hz) rather than desk speakers (near 90 Hz), when nothing is measured.
    public var builtInSpeakers = true
    /// The grips' low band on headphones, 0 to 2.
    public var headphoneLowGain = 1.0
    /// The least the low band keeps when the room carries all of it, 0 to 1.
    public var subLowGain = 0.3
    /// Above the split, every output, 0 to 2.
    public var highGain = 1.0
    public init() {}

    private enum CodingKeys: String, CodingKey { case builtInSpeakers, headphoneLowGain, subLowGain, highGain }

    public init(from decoder: any Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        let d = BassHandoff()
        builtInSpeakers = try c.decodeIfPresent(Bool.self, forKey: .builtInSpeakers) ?? d.builtInSpeakers
        headphoneLowGain = try c.decodeIfPresent(Double.self, forKey: .headphoneLowGain) ?? d.headphoneLowGain
        subLowGain = try c.decodeIfPresent(Double.self, forKey: .subLowGain) ?? d.subLowGain
        highGain = try c.decodeIfPresent(Double.self, forKey: .highGain) ?? d.highGain
    }
}

/// What the listener hears through, as the bass handoff sees it.
public enum HapticOutputKind: String, Sendable {
    case headphones, stereoSpeakers, speakersWithSubwoofer
    public var title: String {
        switch self {
        case .headphones: "Headphones"
        case .stereoSpeakers: "Two speakers"
        case .speakersWithSubwoofer: "Speakers and subwoofer"
        }
    }
}

/// The handoff's decision for one output: where the grips' two bands split, and each band's gain.
public struct HapticBandSplit: Sendable, Equatable {
    public enum CutoffSource: String, Sendable { case none, assumed, virtualBass, measured, subwoofer }
    public var splitHz: Double
    public var lowGain: Double
    public var highGain: Double
    /// How low the room reaches, Hz; 0 on headphones.
    public var speakerCutoffHz: Double
    /// 0 to 1: how much of the felt band the room does not deliver.
    public var missingShare: Double
    public var cutoffSource: CutoffSource
    public init(splitHz: Double, lowGain: Double, highGain: Double, speakerCutoffHz: Double, missingShare: Double, cutoffSource: CutoffSource) {
        self.splitHz = splitHz; self.lowGain = lowGain; self.highGain = highGain
        self.speakerCutoffHz = speakerCutoffHz; self.missingShare = missingShare; self.cutoffSource = cutoffSource
    }
}

extension RenderSettings {
    /// Headphones for headphone and AirPods output; speakers otherwise, with a subwoofer when the applied calibration measured one.
    public var hapticOutputKind: HapticOutputKind {
        switch output {
        case .binaural, .appleSpatial: return .headphones
        case .stereo, .speakers3D:
            if let c = speakerCalibration, c.applies(to: output), c.hasSubwoofer { return .speakersWithSubwoofer }
            return .stereoSpeakers
        }
    }
}

/// One conversion: the sound that went in and what each hand gets, all at one sample rate.
public struct HapticTake: Sendable, Equatable {
    public var sampleRate: Double
    public var sound: [Float]
    public var left: [Float]
    public var right: [Float]
    public var onsets: Int

    public init(sampleRate: Double, sound: [Float], left: [Float], right: [Float], onsets: Int) {
        self.sampleRate = sampleRate; self.sound = sound; self.left = left; self.right = right; self.onsets = onsets
    }

    public var seconds: Double { sampleRate > 0 ? Double(left.count) / sampleRate : 0 }
    public var peak: Float { max(left.reduce(0) { max($0, abs($1)) }, right.reduce(0) { max($0, abs($1)) }) }
    /// -1 when only the left hand moves, 1 when only the right, 0 when they move alike.
    public var balance: Double {
        let l = left.reduce(0.0) { $0 + Double($1) * Double($1) }.squareRoot()
        let r = right.reduce(0.0) { $0 + Double($1) * Double($1) }.squareRoot()
        return l + r > 0 ? (r - l) / (l + r) : 0
    }

    /// The largest magnitude in each of `buckets` equal stretches, for drawing.
    public static func overview(_ samples: [Float], buckets: Int) -> [Float] {
        guard buckets > 0, !samples.isEmpty else { return [] }
        return (0..<buckets).map { b in
            let from = b * samples.count / buckets, to = max(from + 1, (b + 1) * samples.count / buckets)
            return samples[from..<min(to, samples.count)].reduce(0) { max($0, abs($1)) }
        }
    }
}

extension HapticTake {
    /// The largest magnitude within `window` seconds either side of `seconds`, 0 outside the take. For a live level meter.
    public static func level(_ samples: [Float], sampleRate: Double, at seconds: Double, window: Double = 0.025) -> Float {
        guard sampleRate > 0, !samples.isEmpty, seconds.isFinite, seconds >= 0 else { return 0 }
        let centre = Int((seconds * sampleRate).rounded())
        let half = max(1, Int((window * sampleRate).rounded()))
        let from = max(0, centre - half), to = min(samples.count, centre + half + 1)
        guard from < to else { return 0 }
        return min(1, samples[from..<to].reduce(0) { max($0, abs($1)) })
    }

    /// Each hand's level at `seconds` into the take.
    public func levels(at seconds: Double, window: Double = 0.025) -> (left: Float, right: Float) {
        (Self.level(left, sampleRate: sampleRate, at: seconds, window: window),
         Self.level(right, sampleRate: sampleRate, at: seconds, window: window))
    }

    /// Where `seconds` falls along the take, 0 to 1, or nil past its end.
    public func fraction(at seconds: Double) -> Double? {
        guard self.seconds > 0, seconds >= 0, seconds <= self.seconds else { return nil }
        return seconds / self.seconds
    }
}

extension HapticTake {
    /// Both hands at the DualSense's Bluetooth rate, 3 kHz, interleaved: a two-pole low-pass at 1.2 kHz, then the mean of each
    /// group of input samples. What the game's report stream carries.
    public func interleaved3k() -> [Float] {
        let step = max(1, Int((sampleRate / 3000).rounded()))
        let frames = left.count / step
        var out = [Float](repeating: 0, count: frames * 2)
        let a = Float(exp(-2 * Double.pi * 1200 / sampleRate))
        var l1: Float = 0, l2: Float = 0, r1: Float = 0, r2: Float = 0
        for f in 0..<frames {
            var sl: Float = 0, sr: Float = 0
            for n in (f * step)..<((f + 1) * step) {
                l1 += (1 - a) * (left[n] - l1); l2 += (1 - a) * (l1 - l2)
                r1 += (1 - a) * (right[n] - r1); r2 += (1 - a) * (r1 - r2)
                sl += l2; sr += r2
            }
            out[2 * f] = max(-1, min(1, sl / Float(step)))
            out[2 * f + 1] = max(-1, min(1, sr / Float(step)))
        }
        return out
    }
}
