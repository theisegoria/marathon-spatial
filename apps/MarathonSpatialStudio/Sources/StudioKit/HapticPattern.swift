import Foundation

/// A haptic take as an editable Core Haptics pattern (AHAP): a continuous event that follows the take's level and pitch through
/// parameter curves, and a transient event at each hit. Designers can open it in any AHAP editor, and Core Haptics plays it
/// (`CHHapticPattern(contentsOf:)`). Both hands are folded into one pattern; the louder hand sets the level.
public enum HapticPattern {
    /// Core Haptics caps a continuous event at 30 s and a parameter curve at 16 control points.
    static let longestEvent = 30.0, pointsPerCurve = 16

    public struct Transient: Codable, Hashable, Sendable {
        public var time, intensity, sharpness: Double
        public init(time: Double, intensity: Double, sharpness: Double) {
            self.time = time; self.intensity = intensity; self.sharpness = sharpness
        }
    }
    public struct Analysis: Equatable, Sendable {
        public var frameSeconds: Double
        public var intensity: [Double]   // 0 to 1, per frame
        public var sharpness: [Double]   // 0 to 1, per frame: the vibration's pitch from 60 to 300 Hz
        public var transients: [Transient]
    }

    /// Frames of `frameSeconds`; level normalised to the take's peak frame.
    public static func analyse(_ take: HapticTake, frameSeconds: Double = 0.01) -> Analysis {
        let hop = max(1, Int(take.sampleRate * frameSeconds))
        let frames = take.left.count / hop
        var level = [Double](repeating: 0, count: frames), pitch = [Double](repeating: 0, count: frames)
        for f in 0..<frames {
            var power = 0.0, crossings = 0
            var last: Float = 0
            for n in (f * hop)..<((f + 1) * hop) {
                let x = abs(take.left[n]) >= abs(take.right[n]) ? take.left[n] : take.right[n]
                power += Double(x) * Double(x)
                if last < 0 && x >= 0 { crossings += 1 }
                if x != 0 { last = x }
            }
            level[f] = (power / Double(hop)).squareRoot()
            pitch[f] = Double(crossings) / frameSeconds
        }
        let peak = level.max() ?? 0
        let intensity = level.map { peak > 0 ? min(1, $0 / peak) : 0 }
        let sharpness = pitch.map { min(1, max(0, log2(max($0, 60) / 60) / log2(300.0 / 60))) }
        // Hits: the level jumps 6 dB over its recent average, at least 40 ms after the last.
        var transients: [Transient] = []
        var slow = 0.0, lastHit = -1.0
        for f in 0..<frames {
            let t = Double(f) * frameSeconds
            if intensity[f] > 0.08, intensity[f] > 2 * slow, t - lastHit >= 0.04 {
                let top = intensity[f..<min(frames, f + 3)].max() ?? intensity[f]
                transients.append(Transient(time: t, intensity: top, sharpness: sharpness[f]))
                lastHit = t
            }
            slow += 0.15 * (intensity[f] - slow)
        }
        return Analysis(frameSeconds: frameSeconds, intensity: intensity, sharpness: sharpness, transients: transients)
    }

    /// The AHAP document. Silent stretches of a second or more end the continuous event, so a pattern with gaps stays cheap.
    /// `transients` replaces the hits the analysis finds, for hits a designer edited.
    public static func ahap(_ take: HapticTake, transients: [Transient]? = nil) -> [String: Any] {
        var a = analyse(take)
        if let transients { a.transients = transients.map(\.clamped).filter { $0.time <= take.seconds }.sorted { $0.time < $1.time } }
        var pattern: [[String: Any]] = []
        func number(_ x: Double) -> Double { (x * 1000).rounded() / 1000 }
        // Continuous spans: runs of frames above a floor, split at 30 s.
        var spans: [(Int, Int)] = []
        var start: Int?
        var quiet = 0
        let gap = Int(1.0 / a.frameSeconds)
        for f in 0..<a.intensity.count {
            if a.intensity[f] > 0.02 { if start == nil { start = f }; quiet = 0 }
            else if let s = start { quiet += 1; if quiet >= gap { spans.append((s, f - quiet + 1)); start = nil; quiet = 0 } }
            if let s = start, Double(f - s + 1) * a.frameSeconds >= longestEvent { spans.append((s, f + 1)); start = nil; quiet = 0 }
        }
        if let s = start { spans.append((s, a.intensity.count - quiet)) }
        for (from, to) in spans where to > from {
            let time = Double(from) * a.frameSeconds, duration = Double(to - from) * a.frameSeconds
            pattern.append(["Event": [
                "Time": number(time), "EventType": "HapticContinuous", "EventDuration": number(duration),
                "EventParameters": [["ParameterID": "HapticIntensity", "ParameterValue": 1.0],
                                    ["ParameterID": "HapticSharpness", "ParameterValue": 0.5]],
            ] as [String: Any]])
            // Curves of at most 16 points each, one point every few frames, end to end.
            for (id, values) in [("HapticIntensityControl", a.intensity), ("HapticSharpnessControl", a.sharpness.map { $0 - 0.5 })] {
                let step = 3
                var points: [(Double, Double)] = stride(from: from, to: to, by: step).map { (Double($0) * a.frameSeconds, values[$0]) }
                if let last = points.last, last.0 < Double(to - 1) * a.frameSeconds { points.append((Double(to - 1) * a.frameSeconds, values[to - 1])) }
                var i = 0
                while i < points.count {
                    let chunk = Array(points[i..<min(points.count, i + pointsPerCurve)])
                    let begin = chunk[0].0
                    pattern.append(["ParameterCurve": [
                        "ParameterID": id, "Time": number(begin),
                        "ParameterCurveControlPoints": chunk.map { ["Time": number($0.0 - begin), "ParameterValue": number($0.1)] },
                    ] as [String: Any]])
                    i += pointsPerCurve - 1  // the next curve starts where this one ends, so the line is unbroken
                    if i >= points.count - 1 { break }
                }
            }
        }
        for t in a.transients {
            pattern.append(["Event": [
                "Time": number(t.time), "EventType": "HapticTransient",
                "EventParameters": [["ParameterID": "HapticIntensity", "ParameterValue": number(t.intensity)],
                                    ["ParameterID": "HapticSharpness", "ParameterValue": number(t.sharpness)]],
            ] as [String: Any]])
        }
        return ["Version": 1.0, "Metadata": ["Project": "Marathon Spatial Studio", "Created": "audio to haptics"], "Pattern": pattern]
    }

    public static func ahapData(_ take: HapticTake, transients: [Transient]? = nil) throws -> Data {
        try JSONSerialization.data(withJSONObject: ahap(take, transients: transients), options: [.prettyPrinted, .sortedKeys])
    }
}
