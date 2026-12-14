import Foundation

/// What the correction aims the speakers at.
public enum CalibrationTarget: String, Codable, Hashable, Sendable, CaseIterable, Identifiable {
    case flat, inRoom
    public var id: String { rawValue }
    public var title: String {
        switch self {
        case .flat: "Flat"
        case .inRoom: "In-room curve"
        }
    }
    public var summary: String {
        switch self {
        case .flat: "Every frequency at the same level, as a measurement microphone hears it."
        case .inRoom: "A little more bass and a gently falling top, as speakers usually sound best in a room."
        }
    }
}

/// One parametric filter of a correction, as the library's output EQ takes it.
public struct CalibrationFilter: Codable, Hashable, Sendable {
    public enum Kind: Int, Codable, Hashable, Sendable { case peak = 0, lowShelf = 1, highShelf = 2, lowPass = 3, highPass = 4 }
    public var kind: Kind
    public var hz: Double
    public var gainDB: Double
    public var q: Double
    public init(kind: Kind, hz: Double, gainDB: Double, q: Double) { self.kind = kind; self.hz = hz; self.gainDB = gainDB; self.q = q }
}

/// What one output channel gets: its filters (the mains only), level, delay and polarity.
public struct SpeakerChannelCorrection: Codable, Hashable, Sendable {
    public var filters: [CalibrationFilter] = []
    public var trimDB = 0.0
    public var delaySeconds = 0.0
    public var inverted = false
    public init(filters: [CalibrationFilter] = [], trimDB: Double = 0, delaySeconds: Double = 0, inverted: Bool = false) {
        self.filters = filters; self.trimDB = trimDB; self.delaySeconds = delaySeconds; self.inverted = inverted
    }
}

/// A finished speaker calibration, kept in the document: the correction the engine applies on speaker outputs, and the curves the
/// calibration drew, so they can be shown again. Every curve is on the library's grid, 20 Hz to 20.48 kHz in twelfths of an octave.
public struct SpeakerCalibration: Codable, Hashable, Sendable {
    public var date = Date()
    /// 2 for left and right, 3 with a subwoofer.
    public var channels = 2
    public var target = CalibrationTarget.inRoom
    public var tiltDBPerOctave = 0.0
    /// Applied on Speakers and 3D Speakers while true. Off keeps the measurement without using it.
    public var enabled = true
    public var recordings = 0
    public var rejectedRecordings = 0
    /// 0 to 1, from signal to noise, agreement between positions and how many positions were kept.
    public var quality = 0.0
    public var snrDB = 0.0
    public var consistencyDB = 0.0
    public var latencySeconds = 0.0
    public var gridHz: [Double] = []
    /// Per main speaker (left, right): the response as measured, the target at its level, the correction and the prediction.
    public var measuredDB: [[Double]] = []
    public var targetDB: [[Double]] = []
    public var correctionDB: [[Double]] = []
    public var correctedDB: [[Double]] = []
    /// Left, right and, with a subwoofer, the subwoofer.
    public var speakers: [SpeakerChannelCorrection] = []
    /// What the crosstalk canceller should expect of each main speaker once the correction runs, dB on the grid (within 6 dB).
    public var plantDB: [[Double]] = []
    /// How low the mains reach: where their response falls 6 dB under its 200 Hz to 2 kHz level. Nil when not found.
    public var lowCutoffHz: Double?

    public init() {}

    private enum CodingKeys: String, CodingKey {
        case date, channels, target, tiltDBPerOctave, enabled, recordings, rejectedRecordings, quality, snrDB, consistencyDB, latencySeconds
        case gridHz, measuredDB, targetDB, correctionDB, correctedDB, speakers, plantDB, lowCutoffHz
    }

    /// Every field optional, so a calibration saved by an older build, or with fields added later, still opens.
    public init(from decoder: any Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        let d = SpeakerCalibration()
        date = try c.decodeIfPresent(Date.self, forKey: .date) ?? d.date
        channels = try c.decodeIfPresent(Int.self, forKey: .channels) ?? d.channels
        target = (try? c.decodeIfPresent(CalibrationTarget.self, forKey: .target)) ?? d.target
        tiltDBPerOctave = try c.decodeIfPresent(Double.self, forKey: .tiltDBPerOctave) ?? d.tiltDBPerOctave
        enabled = try c.decodeIfPresent(Bool.self, forKey: .enabled) ?? d.enabled
        recordings = try c.decodeIfPresent(Int.self, forKey: .recordings) ?? d.recordings
        rejectedRecordings = try c.decodeIfPresent(Int.self, forKey: .rejectedRecordings) ?? d.rejectedRecordings
        quality = try c.decodeIfPresent(Double.self, forKey: .quality) ?? d.quality
        snrDB = try c.decodeIfPresent(Double.self, forKey: .snrDB) ?? d.snrDB
        consistencyDB = try c.decodeIfPresent(Double.self, forKey: .consistencyDB) ?? d.consistencyDB
        latencySeconds = try c.decodeIfPresent(Double.self, forKey: .latencySeconds) ?? d.latencySeconds
        gridHz = try c.decodeIfPresent([Double].self, forKey: .gridHz) ?? []
        measuredDB = try c.decodeIfPresent([[Double]].self, forKey: .measuredDB) ?? []
        targetDB = try c.decodeIfPresent([[Double]].self, forKey: .targetDB) ?? []
        correctionDB = try c.decodeIfPresent([[Double]].self, forKey: .correctionDB) ?? []
        correctedDB = try c.decodeIfPresent([[Double]].self, forKey: .correctedDB) ?? []
        speakers = try c.decodeIfPresent([SpeakerChannelCorrection].self, forKey: .speakers) ?? []
        plantDB = try c.decodeIfPresent([[Double]].self, forKey: .plantDB) ?? []
        lowCutoffHz = try c.decodeIfPresent(Double.self, forKey: .lowCutoffHz)
    }

    public var hasSubwoofer: Bool { channels == 3 }

    /// Left to right arrival difference the delays make up, milliseconds (positive: the left speaker is delayed).
    public var alignmentMilliseconds: Double {
        guard speakers.count >= 2 else { return 0 }
        return (speakers[0].delaySeconds - speakers[1].delaySeconds) * 1000
    }

    /// A word for the quality figure, for the summary line.
    public var qualityWord: String {
        switch quality {
        case 0.75...: "Good"
        case 0.45..<0.75: "Fair"
        default: "Poor"
        }
    }

    /// The correction is usable on this output.
    public func applies(to output: OutputMode) -> Bool {
        enabled && (output == .stereo || output == .speakers3D) && speakers.count >= 2
    }
}

/// One measured position, as the calibration reports it while it runs.
public struct CalibrationTake: Sendable, Equatable {
    public var latencySeconds: Double
    /// The alignment's peak over its runner-up: under 3 the take is unreliable.
    public var confidence: Double
    /// Each channel's sweep over the background noise, dB.
    public var snrDB: [Double]
    public init(latencySeconds: Double, confidence: Double, snrDB: [Double]) {
        self.latencySeconds = latencySeconds; self.confidence = confidence; self.snrDB = snrDB
    }
    public var isReliable: Bool { confidence >= 3 && (snrDB.min() ?? 0) >= 20 }
    public var verdict: String {
        if confidence < 3 { return "The sweep was hard to find in this recording. Check the microphone and measure again." }
        if let worst = snrDB.min(), worst < 20 { return String(format: "Noisy: the sweep is only %.0f dB over the room's noise.", worst) }
        return String(format: "Clear: %.0f dB over the room's noise.", snrDB.min() ?? 0)
    }
}
