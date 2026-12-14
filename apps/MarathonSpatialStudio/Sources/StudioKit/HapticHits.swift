import Foundation

/// One hit: a transient the hands feel as a tap. Time in seconds into the take, intensity and sharpness 0 to 1 (sharpness is
/// the tap's pitch, as in Core Haptics).
public typealias HapticHit = HapticPattern.Transient

/// A designer's changes to the hits the converter found, kept as changes so they survive moving a slider (which converts again
/// and finds the hits again): found hits taken out, found hits re-weighted, and hits added by hand. Matched by time.
public struct HapticHitEdits: Codable, Hashable, Sendable {
    /// Times of found hits that were taken out.
    public var removed: [Double] = []
    /// Found hits with a new intensity or sharpness, at the found hit's time.
    public var adjusted: [HapticHit] = []
    /// Hits added by hand.
    public var added: [HapticHit] = []

    /// Two hits closer than this are the same hit. Found hits sit on a 10 ms frame grid, at least 40 ms apart.
    public static let tolerance = 0.002

    public init() {}

    public var isEmpty: Bool { removed.isEmpty && adjusted.isEmpty && added.isEmpty }

    static func same(_ a: Double, _ b: Double) -> Bool { abs(a - b) <= tolerance }

    /// The hits after these edits, in time order.
    public func apply(to found: [HapticHit]) -> [HapticHit] {
        var hits = found.compactMap { hit -> HapticHit? in
            if removed.contains(where: { Self.same($0, hit.time) }) { return nil }
            // A re-weighted hit keeps the found hit's time, so it lines up with the take exactly.
            return adjusted.first { Self.same($0.time, hit.time) }.map { HapticHit(time: hit.time, intensity: $0.intensity, sharpness: $0.sharpness) } ?? hit
        }
        for hit in added where !hits.contains(where: { Self.same($0.time, hit.time) }) { hits.append(hit) }
        return hits.sorted { $0.time < $1.time }
    }

    /// Takes out the hit at `time`: an added hit is forgotten, a found hit is marked removed.
    public mutating func remove(at time: Double) {
        if let i = added.firstIndex(where: { Self.same($0.time, time) }) { added.remove(at: i); return }
        adjusted.removeAll { Self.same($0.time, time) }
        if !removed.contains(where: { Self.same($0, time) }) { removed.append(time) }
    }

    /// Sets the intensity and sharpness of the hit at `hit.time`. `found` says whether the converter found that hit.
    public mutating func update(_ hit: HapticHit, found: Bool) {
        let hit = hit.clamped
        if let i = added.firstIndex(where: { Self.same($0.time, hit.time) }) { added[i] = hit; return }
        guard found else { added.append(hit); return }
        if let i = adjusted.firstIndex(where: { Self.same($0.time, hit.time) }) { adjusted[i] = hit } else { adjusted.append(hit) }
    }

    /// Adds a hit by hand. Where a found hit was removed at the same time, it comes back with the new values instead.
    public mutating func add(_ hit: HapticHit, found: [HapticHit]) {
        let hit = hit.clamped
        if let i = removed.firstIndex(where: { Self.same($0, hit.time) }) {
            removed.remove(at: i)
            if let original = found.first(where: { Self.same($0.time, hit.time) }) {
                update(HapticHit(time: original.time, intensity: hit.intensity, sharpness: hit.sharpness), found: true)
                return
            }
        }
        update(hit, found: found.contains { Self.same($0.time, hit.time) })
    }
}

extension HapticPattern.Transient {
    var clamped: Self {
        Self(time: max(0, time), intensity: min(1, max(0, intensity)), sharpness: min(1, max(0, sharpness)))
    }

    /// The hit after (`forward`) or before the one at `time` in time-ordered `hits`. With no current hit, the first or last.
    /// Stays put at either end.
    public static func step(from time: Double?, in hits: [Self], forward: Bool) -> Self? {
        guard !hits.isEmpty else { return nil }
        guard let time else { return forward ? hits.first : hits.last }
        if forward { return hits.first { $0.time > time + HapticHitEdits.tolerance } ?? hits.last }
        return hits.last { $0.time < time - HapticHitEdits.tolerance } ?? hits.first
    }

    /// The hit nearest `time`, if one lies within `within` seconds.
    public static func nearest(to time: Double, in hits: [Self], within: Double) -> Self? {
        hits.min { abs($0.time - time) < abs($1.time - time) }.flatMap { abs($0.time - time) <= within ? $0 : nil }
    }
}

/// Second marks for a time ruler: a step that keeps labels at least `minimumSpacing` points apart across `width` points.
public enum HapticRuler {
    public static let steps: [Double] = [0.01, 0.02, 0.05, 0.1, 0.2, 0.25, 0.5, 1, 2, 5, 10, 15, 30, 60]

    public static func step(seconds: Double, width: Double, minimumSpacing: Double = 56) -> Double {
        guard seconds > 0, width > 0 else { return 1 }
        let perSecond = width / seconds
        return steps.first { $0 * perSecond >= minimumSpacing } ?? steps.last!
    }

    /// The marks from 0 to `seconds`, inclusive where it lands on one.
    public static func marks(seconds: Double, step: Double) -> [Double] {
        guard seconds > 0, step > 0 else { return [] }
        return (0...Int((seconds / step + 1e-9).rounded(.down))).map { Double($0) * step }
    }

    /// "0.25 s", "2 s": as few decimals as the step needs.
    public static func label(_ seconds: Double, step: Double) -> String {
        let decimals = step >= 1 ? 0 : (step >= 0.1 && (step * 10).rounded() == step * 10 ? 1 : 2)
        return "\(seconds.formatted(.number.precision(.fractionLength(decimals)))) s"
    }
}

extension HapticFeelSettings {
    /// The hits a take carries once this project's edits are applied: what the ruler shows and what export and the controller
    /// play.
    public func hits(for take: HapticTake) -> [HapticHit] {
        hitEdits.apply(to: HapticPattern.analyse(take).transients)
    }

    /// The settings that change the conversion itself; hit edits do not, so editing a hit does not convert again, and neither do
    /// the settings only the game host reads (simulation grips, precursors, the pad speaker). The haptic mix does: the preview
    /// plays at its character's bus level.
    public var conversion: HapticFeelSettings {
        var s = self
        s.hitEdits = HapticHitEdits()
        s.simulationGrips = nil
        s.failurePrecursors = nil
        s.padSpeaker = nil
        return s
    }

    /// The host-only settings carried over a reset of the conversion sliders.
    public func keepingHostSettings(of other: HapticFeelSettings) -> HapticFeelSettings {
        var s = self
        s.hitEdits = other.hitEdits
        s.simulationGrips = other.simulationGrips
        s.failurePrecursors = other.failurePrecursors
        s.padSpeaker = other.padSpeaker
        return s
    }
}
