import AVFoundation
import Foundation

/// The room the listener sits in, which the headphone room floor matches: a rendered room that disagrees with the real one pulls
/// sound back into the head. Typical rooms, or one read from a recorded impulse response.
public enum ListeningRoomKind: String, Codable, Hashable, Sendable, CaseIterable, Identifiable {
    case treatedStudio, livingRoom, bedroom, office, largeRoom, recording
    public var id: String { rawValue }

    /// The typical rooms, in the picker's order. `recording` is reached by loading a recording.
    public static let presets: [ListeningRoomKind] = [.treatedStudio, .livingRoom, .bedroom, .office, .largeRoom]

    public var title: String {
        switch self {
        case .treatedStudio: "Treated studio"
        case .livingRoom: "Living room"
        case .bedroom: "Bedroom"
        case .office: "Office"
        case .largeRoom: "Large room"
        case .recording: "My recording"
        }
    }

    public var summary: String {
        switch self {
        case .treatedStudio: "Acoustic panels, a short dry decay: sound stays close and clear."
        case .livingRoom: "Sofa, rug and a few hard walls: an ordinary home room."
        case .bedroom: "Soft furnishings soak up the highs: a small, muffled room."
        case .office: "Hard desks, glass and walls: bright, with quick early echoes."
        case .largeRoom: "A big open space, such as a hall or an open-plan floor: a long, distant tail."
        case .recording: "Matched to an impulse response recorded in your room."
        }
    }

    public var symbol: String {
        switch self {
        case .treatedStudio: "waveform.badge.mic"
        case .livingRoom: "sofa"
        case .bedroom: "bed.double"
        case .office: "desktopcomputer"
        case .largeRoom: "building.columns"
        case .recording: "mic"
        }
    }
}

/// What the library read from a recorded impulse response, kept in the document so the project carries the room.
public struct RoomRecordingFit: Codable, Hashable, Sendable {
    /// The recording's file name, without its extension.
    public var name: String
    /// Mid-band RT60 (T30 where the decay has the range, else T20), seconds.
    public var rt60Seconds: Double
    /// Mid-band T20 and T30, seconds; 0 when out of range.
    public var t20Seconds: Double
    public var t30Seconds: Double
    /// Mid-band early decay time, seconds.
    public var edtSeconds: Double
    /// Direct-to-reverberant ratio, dB.
    public var drrDB: Double
    /// RT60 at 5 kHz over the mid-band RT60: under 1 is a dull top.
    public var brightness: Double
    /// Not measured: the library's assumed early-reflection density, 0 to 1.
    public var earlyDensity: Double
    /// Size class inferred from the RT60, cubic metres.
    public var volumeM3: Double

    public init(name: String, rt60Seconds: Double, t20Seconds: Double, t30Seconds: Double, edtSeconds: Double, drrDB: Double,
                brightness: Double, earlyDensity: Double, volumeM3: Double) {
        self.name = name; self.rt60Seconds = rt60Seconds; self.t20Seconds = t20Seconds; self.t30Seconds = t30Seconds
        self.edtSeconds = edtSeconds; self.drrDB = drrDB; self.brightness = brightness; self.earlyDensity = earlyDensity
        self.volumeM3 = volumeM3
    }

    /// One line for the card's caption.
    public var brightnessWord: String {
        switch brightness {
        case ..<0.55: "dull"
        case ..<0.8: "warm"
        default: "bright"
        }
    }
}

/// The listener's room for the room floor. Nil in RenderSettings is Default: the original floor.
public struct ListeningRoom: Codable, Hashable, Sendable {
    public var kind: ListeningRoomKind
    /// Set when `kind` is `recording`.
    public var recording: RoomRecordingFit?

    public init(_ kind: ListeningRoomKind) { self.kind = kind }
    public init(recording: RoomRecordingFit) { kind = .recording; self.recording = recording }

    private enum CodingKeys: String, CodingKey { case kind, recording }

    /// A kind this version does not know reads as a living room, the most ordinary room, so a newer document still opens.
    public init(from decoder: any Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        kind = (try? c.decodeIfPresent(ListeningRoomKind.self, forKey: .kind)) ?? .livingRoom
        recording = try? c.decodeIfPresent(RoomRecordingFit.self, forKey: .recording)
        if kind == .recording, recording == nil { kind = .livingRoom }
    }

    public var title: String { kind == .recording ? (recording?.name ?? kind.title) : kind.title }
}

public extension RenderSettings {
    /// The room floor's room on headphone output; nil is Default. Only binaural output matches a room.
    var matchedRoom: ListeningRoom? {
        guard output == .binaural, roomFloorDB != nil else { return nil }
        return listeningRoom
    }

    /// Head-orientation prediction (headphones): on unless the document turned it off. Turning it back on writes nothing.
    var headPredictionEnabled: Bool {
        get { headPrediction ?? true }
        set { headPrediction = newValue ? nil : false }
    }
}

/// Reads an impulse response file as one channel (the first) at its own rate. Through AVAudioFile, which opens no device.
public enum RoomRecordingFile {
    public struct Unreadable: LocalizedError {
        public var errorDescription: String?
    }

    public static func readMono(_ url: URL, maxSeconds: Double = 10) throws -> (samples: [Float], rate: Double) {
        let file: AVAudioFile
        do { file = try AVAudioFile(forReading: url, commonFormat: .pcmFormatFloat32, interleaved: false) } catch {
            throw Unreadable(errorDescription: "\(url.lastPathComponent) is not an audio file this Mac can read.")
        }
        let rate = file.processingFormat.sampleRate
        let frames = AVAudioFrameCount(min(Double(file.length), rate * maxSeconds))
        guard frames > 0, let buffer = AVAudioPCMBuffer(pcmFormat: file.processingFormat, frameCapacity: frames) else {
            throw Unreadable(errorDescription: "\(url.lastPathComponent) holds no audio.")
        }
        try file.read(into: buffer, frameCount: frames)
        guard let channel = buffer.floatChannelData?[0] else { throw Unreadable(errorDescription: "\(url.lastPathComponent) holds no audio.") }
        return (Array(UnsafeBufferPointer(start: channel, count: Int(buffer.frameLength))), rate)
    }
}

/// Motion-to-sound latency of headphone head tracking, as the engine measured it over the blocks it rendered.
public struct HeadLatencyReadout: Sendable, Equatable {
    public var lastMs: Double
    public var meanMs: Double
    public var p95Ms: Double
    public var maxMs: Double
    public var poseAgeMs: Double
    public var renderToEarMs: Double
    public var predictionMs: Double
    public var blocks: UInt64

    public init(lastMs: Double = 0, meanMs: Double = 0, p95Ms: Double = 0, maxMs: Double = 0, poseAgeMs: Double = 0,
                renderToEarMs: Double = 0, predictionMs: Double = 0, blocks: UInt64 = 0) {
        self.lastMs = lastMs; self.meanMs = meanMs; self.p95Ms = p95Ms; self.maxMs = maxMs; self.poseAgeMs = poseAgeMs
        self.renderToEarMs = renderToEarMs; self.predictionMs = predictionMs; self.blocks = blocks
    }

    /// Below this, a sound field turning late with the head is not noticed.
    public static let imperceptibleMs = 60.0
    public static let explanation = "Time from turning your head to hearing the sound move; under 60 ms is imperceptible."

    public var hasData: Bool { blocks > 0 }
    public var isImperceptible: Bool { hasData && p95Ms < Self.imperceptibleMs }

    /// "24 ms mean · 31 ms p95", or a dash before anything was measured.
    public var summary: String {
        guard hasData else { return "–" }
        return String(format: "%.0f ms mean · %.0f ms p95", meanMs, p95Ms)
    }

    public var verdict: String {
        guard hasData else { return "Play with head tracking on to measure." }
        if isImperceptible { return "Imperceptible" }
        return "Noticeable lag: try a shorter output buffer."
    }
}

/// Core Motion time to the library's host time. CMLogItem.timestamp is seconds since the device booted, on the uptime clock that
/// mach_absolute_time counts in ticks; mach_timebase_info gives the ticks-to-nanoseconds fraction.
public enum HostTime {
    public static let ticksPerNanosecond: Double = {
        var info = mach_timebase_info_data_t()
        mach_timebase_info(&info)
        return info.numer == 0 ? 1 : Double(info.denom) / Double(info.numer)
    }()

    /// Zero (an untimed pose) for a missing or negative timestamp.
    public static func ticks(uptimeSeconds: Double) -> UInt64 {
        guard uptimeSeconds.isFinite, uptimeSeconds > 0 else { return 0 }
        return UInt64(uptimeSeconds * 1e9 * ticksPerNanosecond)
    }
}
