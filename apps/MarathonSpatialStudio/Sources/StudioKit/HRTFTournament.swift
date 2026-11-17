import Foundation

/// How a project's HRTF set was chosen by a Find My HRTF test. Every field but the method and the winner decodes when absent, so
/// records from later versions keep opening, and a method this version does not know reads as the round robin.
public struct HRTFFitRecord: Codable, Hashable, Sendable {
    public enum Method: String, Codable, Hashable, Sendable {
        /// The first test: four bursts per head, front or behind; the head heard right most often won.
        case roundRobin
        /// The adaptive tournament: front or behind and above or below, the sounds going to the heads still in the running.
        case tournament
    }
    public var method: Method
    public var winner: String
    /// The chance, by the test's own model, that the winner is the best of the heads tried; 0 to 1. Nil for the round robin.
    public var confidence: Double?
    public var trials: Int
    public var candidates: [String]
    public var runnerUp: String?
    public var date: Date?

    public init(method: Method, winner: String, confidence: Double? = nil, trials: Int, candidates: [String], runnerUp: String? = nil,
                date: Date? = nil) {
        self.method = method
        self.winner = winner
        self.confidence = confidence
        self.trials = trials
        self.candidates = candidates
        self.runnerUp = runnerUp
        self.date = date
    }

    private var heads: String { candidates.count == 1 ? "1 head" : "\(candidates.count) heads" }

    /// One line for the inspector.
    public var summary: String {
        switch method {
        case .tournament:
            let sure = confidence.map { " (\(Int(($0 * 100).rounded())) % sure)" } ?? ""
            return "Chosen by Find My HRTF from \(heads) in \(trials) sounds\(sure)."
        case .roundRobin:
            return "Chosen by Find My HRTF from \(heads)."
        }
    }

    private enum CodingKeys: String, CodingKey { case method, winner, confidence, trials, candidates, runnerUp, date }

    public init(from decoder: any Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        method = (try? c.decodeIfPresent(Method.self, forKey: .method)) ?? .roundRobin
        winner = try c.decode(String.self, forKey: .winner)
        confidence = try c.decodeIfPresent(Double.self, forKey: .confidence)
        trials = try c.decodeIfPresent(Int.self, forKey: .trials) ?? 0
        candidates = try c.decodeIfPresent([String].self, forKey: .candidates) ?? [winner]
        runnerUp = try c.decodeIfPresent(String.self, forKey: .runnerUp)
        date = try c.decodeIfPresent(Date.self, forKey: .date)
    }
}

/// The analytic sphere heads a candidate id can name: "sphere" is the 0.0875 m average head, "sphere:0.0800" one of 8 cm.
public enum HRTFSphereVariant {
    public static let averageRadius = 0.0875

    public static func id(radius: Double) -> String { String(format: "sphere:%.4f", radius) }

    /// The radius an id names, or nil when it names no sphere. Radii outside 3 to 20 cm name none.
    public static func radius(for id: String) -> Double? {
        if id == "sphere" { return averageRadius }
        guard id.hasPrefix("sphere:"), let r = Double(id.dropFirst("sphere:".count)), r > 0.03, r < 0.2 else { return nil }
        return r
    }
}

/// "Find My HRTF" as an adaptive tournament. From a field of heads (a catalogue's shortlist, about six), it finds the one the listener
/// localises best in about twenty sounds.
///
/// Each sound comes from one of four places, in front or behind and above or below, through one head, and the listener says where.
/// The two halves of the answer are scored apart: front-back confusion and wrong elevation are the two failures a borrowed head
/// causes, from the pinna cues it gets wrong. Each head's hit rate has a Beta posterior. The first round plays every head once; after
/// that each sound goes to a head by top-two Thompson sampling (Russo 2016) among the heads still in the running (a chance of 5 % or
/// more of being the best), so the sounds gather where the decision is. The test stops when one head is the best with the target
/// confidence, or at the trial limit. A simulated listener who hears one head at 90 % and the others at 50 to 65 % is found in about
/// nine runs of ten from six heads (the tests pin it).
///
/// Everything is deterministic for a seed and the answers given, so taking an answer back replays the rest exactly.
public struct HRTFTournament: Sendable, Equatable {
    public enum Side: String, Sendable, Equatable, CaseIterable { case front, behind }
    public enum Height: String, Sendable, Equatable, CaseIterable { case above, below }
    public struct Answer: Hashable, Sendable {
        public var side: Side
        public var height: Height
        public init(_ side: Side, _ height: Height) {
            self.side = side
            self.height = height
        }
    }
    public struct Trial: Sendable, Equatable, Identifiable {
        public var id: Int
        public var set: String
        public var round: Int
        public var truth: Answer
        /// Degrees to the right of straight ahead: 30 or -30 in front, 150 or -150 behind.
        public var azimuthDegrees: Double
        /// 35 above, -25 below: inside every vendored set's measured range.
        public var elevationDegrees: Double
    }
    public enum RoundKind: String, Sendable, Equatable {
        /// Every head once.
        case meet
        /// The sounds go to the heads still in the running.
        case narrowing
        /// Two heads left.
        case final
    }
    public struct Round: Sendable, Equatable {
        public var kind: RoundKind
        public var firstTrial: Int
    }
    public struct Settings: Sendable, Equatable {
        public var maxTrials = 24
        public var minTrials = 10
        public var confidenceTarget = 0.9
        /// A head stays in the running while its chance of being the best is at least this.
        public var contenderFloor = 0.05
        public var draws = 1000
        public init() {}
    }
    public struct Standing: Sendable, Equatable, Identifiable {
        public var set: String
        public var asked: Int
        /// Halves of answers right: two per sound.
        public var cuesRight: Int
        public var probability: Double
        public var inTheRunning: Bool
        public var id: String { self.set }
        public var accuracy: Double { asked > 0 ? Double(cuesRight) / Double(2 * asked) : 0 }
    }

    /// Heads a test should start from: more and twenty sounds stop being enough.
    public static let fieldSize = 6

    public let candidates: [String]
    public let settings: Settings
    public let seed: UInt64
    private let priorHits: [Double]
    public private(set) var trials: [Trial] = []
    public private(set) var answers: [Answer] = []
    public private(set) var rounds: [Round] = []
    /// Each candidate's chance of being the best, in candidate order.
    public private(set) var probabilities: [Double]
    public private(set) var isFinished = false
    private var hits: [Double]
    private var misses: [Double]
    private var rng = Rng(seed: 0)
    private var meet: [Int] = []

    /// anthropometricDistances, in standard deviations per candidate (a catalogue's ranking; nil or negative unknown), give heads
    /// close to the listener's size a head start worth up to one right answer, which the listening soon outweighs.
    public init(candidates: [String], anthropometricDistances: [Double?]? = nil, settings: Settings = Settings(), seed: UInt64 = 0x5EA7) {
        var unique: [String] = []
        for c in candidates where !unique.contains(c) { unique.append(c) }
        self.candidates = unique
        self.settings = settings
        self.seed = seed
        priorHits = unique.indices.map { i in
            guard let d = anthropometricDistances?[safe: i] ?? nil, d >= 0 else { return 0 }
            return exp(-0.5 * d * d)
        }
        probabilities = unique.isEmpty ? [] : Array(repeating: 1 / Double(unique.count), count: unique.count)
        hits = []
        misses = []
        replay()
    }

    // MARK: Answering

    public var current: Trial? { isFinished ? nil : trials.last.flatMap { $0.id == answers.count ? $0 : nil } }
    public var answeredCount: Int { answers.count }

    public mutating func answer(_ answer: Answer) {
        guard current != nil else { return }
        answers.append(answer)
        advance()
    }

    /// Takes back the last answer; the test resumes exactly where it was.
    public mutating func undo() {
        guard !answers.isEmpty else { return }
        answers.removeLast()
        replay()
    }

    // MARK: Reading

    public var round: Round? { rounds.last }
    /// The heads still in the running, best first.
    public var contenders: [String] { order.filter { probabilities[$0] >= settings.contenderFloor || isLeader($0) }.map { candidates[$0] } }
    public var leader: String? { order.first.map { candidates[$0] } }
    public var winner: String? { isFinished ? leader : nil }
    public var runnerUp: String? { isFinished && order.count > 1 ? candidates[order[1]] : nil }
    /// The winner's chance of being the best of the field, by the test's model.
    public var confidence: Double? { isFinished ? order.first.map { probabilities[$0] } : nil }

    /// Best first.
    public var standings: [Standing] {
        let running = Set(contenders)
        return order.map { i in
            let mine = trials.indices.filter { $0 < answers.count && trials[$0].set == candidates[i] }
            let right = mine.reduce(0) { $0 + score(trials[$1], answers[$1]).count }
            return Standing(set: candidates[i], asked: mine.count, cuesRight: right, probability: probabilities[i], inTheRunning: running.contains(candidates[i]))
        }
    }

    public func record(date: Date? = nil) -> HRTFFitRecord? {
        guard let winner else { return nil }
        return HRTFFitRecord(method: .tournament, winner: winner, confidence: confidence, trials: answers.count, candidates: candidates,
                             runnerUp: runnerUp, date: date)
    }

    /// The listener's answer scored: how many of its two halves were right.
    public func score(_ trial: Trial, _ answer: Answer) -> (side: Bool, height: Bool, count: Int) {
        let side = trial.truth.side == answer.side, height = trial.truth.height == answer.height
        return (side, height, (side ? 1 : 0) + (height ? 1 : 0))
    }

    // MARK: The engine

    /// Candidates by probability, then posterior mean, then their own order.
    private var order: [Int] {
        candidates.indices.sorted { a, b in
            if probabilities[a] != probabilities[b] { return probabilities[a] > probabilities[b] }
            let ma = hits[a] / (hits[a] + misses[a]), mb = hits[b] / (hits[b] + misses[b])
            return ma != mb ? ma > mb : a < b
        }
    }

    private func isLeader(_ i: Int) -> Bool { order.first == i }

    /// Rebuilds every trial and posterior from the seed and the answers.
    private mutating func replay() {
        let k = candidates.count
        hits = priorHits.map { 1 + $0 }
        misses = Array(repeating: 1, count: k)
        probabilities = k == 0 ? [] : Array(repeating: 1 / Double(k), count: k)
        trials = []
        rounds = []
        isFinished = k <= 1
        guard k > 1 else { return }
        var r = Rng(seed: seed)
        // Round one: every head once, in a shuffled order.
        meet = Array(candidates.indices)
        for i in stride(from: meet.count - 1, to: 0, by: -1) { meet.swapAt(i, Int(r.next() % UInt64(i + 1))) }
        rounds = [Round(kind: .meet, firstTrial: 0)]
        schedule(meet[0], &r)
        rng = r
        advance()
    }

    /// Takes in every answer not yet scored, scheduling the next trial after each, until the answers run out or the test ends.
    private mutating func advance() {
        let k = candidates.count
        var r = rng
        defer { rng = r }
        while answers.count >= trials.count, !isFinished {
            // The trial just answered.
            let t = trials[trials.count - 1], s = score(t, answers[t.id])
            let i = candidates.firstIndex(of: t.set)!
            hits[i] += Double(s.count)
            misses[i] += Double(2 - s.count)
            let n = trials.count
            if n < k {
                schedule(meet[n], &r)
                continue
            }
            probabilities = estimate(Rng(seed: seed ^ 0xB357_0000 ^ UInt64(n)))
            let best = probabilities.max() ?? 0
            if n >= settings.maxTrials || (n >= max(settings.minTrials, k) && best >= settings.confidenceTarget) {
                isFinished = true
                break
            }
            let running = contenderIndices
            let kind: RoundKind = running.count <= 2 ? .final : .narrowing
            if rounds.last?.kind != kind, rounds.last?.kind != .final { rounds.append(Round(kind: kind, firstTrial: n)) }
            // Once in the final, the final's two stay the field.
            let field = rounds.last?.kind == .final ? Array(order.prefix(2)) : running
            schedule(pick(field, &r), &r)
        }
    }

    private var contenderIndices: [Int] {
        let o = order
        return o.filter { probabilities[$0] >= settings.contenderFloor || $0 == o.first }
    }

    private mutating func schedule(_ head: Int, _ rng: inout Rng) {
        let side: Side = rng.next() & 1 == 0 ? .front : .behind
        let height: Height = rng.next() & 1 == 0 ? .above : .below
        let sign: Double = rng.next() & 1 == 0 ? 1 : -1
        trials.append(Trial(id: trials.count, set: candidates[head], round: rounds.count, truth: Answer(side, height),
                            azimuthDegrees: sign * (side == .front ? 30 : 150), elevationDegrees: height == .above ? 35 : -25))
    }

    /// Top-two Thompson sampling: the head whose sampled hit rate is highest, or half the time the head that beats it in a resample.
    private func pick(_ field: [Int], _ rng: inout Rng) -> Int {
        guard field.count > 1 else { return field.first ?? 0 }
        func top(_ rng: inout Rng) -> Int {
            var best = field[0], bestValue = -1.0
            for i in field {
                let v = rng.beta(hits[i], misses[i])
                if v > bestValue { best = i; bestValue = v }
            }
            return best
        }
        let leader = top(&rng)
        guard rng.uniform() < 0.5 else { return leader }
        for _ in 0..<50 {
            let challenger = top(&rng)
            if challenger != leader { return challenger }
        }
        return field.first { $0 != leader }!
    }

    /// Each head's chance of having the highest hit rate, by sampling the posteriors.
    private func estimate(_ seeded: Rng) -> [Double] {
        var rng = seeded
        var wins = Array(repeating: 0, count: candidates.count)
        for _ in 0..<settings.draws {
            var best = 0, bestValue = -1.0
            for i in candidates.indices {
                let v = rng.beta(hits[i], misses[i])
                if v > bestValue { best = i; bestValue = v }
            }
            wins[best] += 1
        }
        return wins.map { Double($0) / Double(settings.draws) }
    }

    /// SplitMix64, with Gamma by Marsaglia and Tsang (shapes here are always at least 1).
    struct Rng: Sendable, Equatable {
        var state: UInt64
        init(seed: UInt64) { state = seed }
        mutating func next() -> UInt64 {
            state &+= 0x9E37_79B9_7F4A_7C15
            var z = state
            z = (z ^ (z >> 30)) &* 0xBF58_476D_1CE4_E5B9
            z = (z ^ (z >> 27)) &* 0x94D0_49BB_1331_11EB
            return z ^ (z >> 31)
        }
        mutating func uniform() -> Double { (Double(next() >> 11) + 0.5) / Double(1 << 53) }
        mutating func normal() -> Double { sqrt(-2 * log(uniform())) * cos(2 * .pi * uniform()) }
        mutating func gamma(_ shape: Double) -> Double {
            let d = shape - 1.0 / 3.0, c = 1 / sqrt(9 * d)
            while true {
                let x = normal(), v0 = 1 + c * x
                guard v0 > 0 else { continue }
                let v = v0 * v0 * v0, u = uniform()
                if log(u) < 0.5 * x * x + d - d * v + d * log(v) { return d * v }
            }
        }
        mutating func beta(_ a: Double, _ b: Double) -> Double {
            let x = gamma(a), y = gamma(b)
            return x / (x + y)
        }
    }
}

extension Array {
    fileprivate subscript(safe index: Int) -> Element? { indices.contains(index) ? self[index] : nil }
}
