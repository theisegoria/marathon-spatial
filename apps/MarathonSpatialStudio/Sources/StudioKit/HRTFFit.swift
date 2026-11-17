import Foundation

/// A short listening test that finds the HRTF set that suits a listener best. Front-back confusion is the commonest failure of a
/// borrowed head, so each set plays noise bursts from ahead and behind, in a shuffled order, and the listener says which. The set
/// they hear right most often wins; a tie goes to the set listed first.
public struct HRTFFit: Sendable, Equatable {
    public enum Side: String, Sendable, Equatable, CaseIterable { case front, behind }
    public struct Trial: Sendable, Equatable, Identifiable {
        public var id: Int
        public var set: String
        public var side: Side
        /// Degrees to the right of straight ahead: 30 or -30 in front, 150 or -150 behind.
        public var azimuthDegrees: Double
    }
    public struct Score: Sendable, Equatable, Identifiable {
        public var set: String
        public var correct: Int
        public var asked: Int
        public var id: String { self.set }
        public var fraction: Double { asked > 0 ? Double(correct) / Double(asked) : 0 }
    }

    public private(set) var trials: [Trial]
    public private(set) var answers: [Int: Side] = [:]
    public let candidates: [String]

    /// Each candidate plays four bursts: front left, front right, behind left and behind right, all shuffled with the seed.
    public init(candidates: [String], seed: UInt64 = 0x5EA7) {
        self.candidates = candidates
        var all: [Trial] = []
        for set in candidates {
            for (side, azimuth) in [(Side.front, 30.0), (.front, -30.0), (.behind, 150.0), (.behind, -150.0)] {
                all.append(Trial(id: all.count, set: set, side: side, azimuthDegrees: azimuth))
            }
        }
        var rng = SplitMix(seed: seed)
        for i in stride(from: all.count - 1, to: 0, by: -1) { all.swapAt(i, Int(rng.next() % UInt64(i + 1))) }
        trials = all.enumerated().map { var t = $0.element; t.id = $0.offset; return t }
    }

    public var current: Trial? { trials.first { answers[$0.id] == nil } }
    public var answeredCount: Int { answers.count }
    public var isFinished: Bool { answers.count == trials.count }

    public mutating func answer(_ side: Side) {
        guard let trial = current else { return }
        answers[trial.id] = side
    }

    /// Takes back the last answer.
    public mutating func undo() {
        guard let last = trials.last(where: { answers[$0.id] != nil }) else { return }
        answers[last.id] = nil
    }

    /// Best first; equal scores keep the candidates' order.
    public var scores: [Score] {
        let rows = candidates.map { set in
            let mine = trials.filter { $0.set == set && answers[$0.id] != nil }
            return Score(set: set, correct: mine.filter { answers[$0.id] == $0.side }.count, asked: mine.count)
        }
        return rows.enumerated().sorted { a, b in
            a.element.fraction != b.element.fraction ? a.element.fraction > b.element.fraction : a.offset < b.offset
        }.map(\.element)
    }

    public var best: String? { isFinished ? scores.first?.set : nil }

    private struct SplitMix {
        var state: UInt64
        init(seed: UInt64) { state = seed }
        mutating func next() -> UInt64 {
            state &+= 0x9E37_79B9_7F4A_7C15
            var z = state
            z = (z ^ (z >> 30)) &* 0xBF58_476D_1CE4_E5B9
            z = (z ^ (z >> 27)) &* 0x94D0_49BB_1331_11EB
            return z ^ (z >> 31)
        }
    }
}

extension HRTFFit {
    /// The finished test as the project records it.
    public func record(date: Date? = nil) -> HRTFFitRecord? {
        guard let best else { return nil }
        return HRTFFitRecord(method: .roundRobin, winner: best, trials: answeredCount, candidates: candidates,
                             runnerUp: scores.dropFirst().first?.set, date: date)
    }
}
