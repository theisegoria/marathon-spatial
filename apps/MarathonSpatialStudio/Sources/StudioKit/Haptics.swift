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
public struct HapticSettings: Codable, Hashable, Sendable {
    public var character = HapticCharacter.general
    public var strength = 1.0
    public var lowEnd = 1.0
    public var buzz = 1.0
    public var hits = 1.0
    /// How far a sound to one side leans into that hand. 0 keeps both hands equal.
    public var spread = 1.6
    public init() {}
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
