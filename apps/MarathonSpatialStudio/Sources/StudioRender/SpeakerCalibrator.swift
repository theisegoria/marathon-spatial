import CStudioBridge
import Foundation
import StudioKit

/// A speaker calibration on the library (ms_speaker_cal_*): it makes the test signal, takes each microphone recording, and analyses
/// them into the correction a document keeps. It opens no device: the host plays the signal and records.
public final class SpeakerCalibrator: CalibrationAnalysing, @unchecked Sendable {
    public let sampleRate: Double
    public let channels: Int
    /// The test signal, interleaved over `channels`: each speaker's sweep in turn, with silence between.
    public let signal: [Float]
    /// Frames each recording should hold: the signal and half a second of output-to-input latency.
    public let recordingFrames: Int
    private let lock = NSLock()
    nonisolated(unsafe) private var cal: OpaquePointer?

    public init(sampleRate: Double, channels: Int) throws {
        guard channels == 2 || channels == 3 else { throw LibraryError(status: MS_ERR_INVALID_ARGUMENT, context: "Speaker calibration needs 2 or 3 channels") }
        var s = ms_speaker_cal_signal()
        ms_speaker_cal_signal_default(&s, Float(sampleRate), UInt32(channels))
        let frames = Int(ms_speaker_cal_signal_frames(&s))
        guard frames > 0 else { throw LibraryError(status: MS_ERR_INVALID_ARGUMENT, context: "The calibration signal") }
        var samples = [Float](repeating: 0, count: frames * channels)
        try check(ms_speaker_cal_generate(&s, &samples, UInt32(frames)), "Making the calibration signal")
        var made: OpaquePointer?
        try check(ms_speaker_cal_create(&s, &made), "Starting the calibration")
        cal = made
        self.sampleRate = sampleRate
        self.channels = channels
        signal = samples
        recordingFrames = Int(ms_speaker_cal_recording_frames(&s, 0.5))
    }

    deinit { ms_speaker_cal_destroy(cal) }

    public var signalSeconds: Double { Double(signal.count / channels) / sampleRate }
    public var recordingCount: Int { lock.withLock { Int(ms_speaker_cal_recording_count(cal)) } }

    /// Adds one position's mono recording, made at the signal's rate and started no later than the signal.
    public func add(recording mono: [Float]) throws -> CalibrationTake {
        try lock.withLock {
            var take = ms_speaker_cal_take()
            try check(ms_speaker_cal_add_recording(cal, mono, UInt32(mono.count), &take), "Reading the recording")
            let count = self.channels
            let snr: [Double] = withUnsafeBytes(of: take.snr_db) { raw in raw.bindMemory(to: Float.self).prefix(count).map { Double($0) } }
            return CalibrationTake(latencySeconds: Double(take.latency_s), confidence: Double(take.confidence), snrDB: snr)
        }
    }

    /// Drops the last recording, to measure that position again.
    public func removeLast() {
        lock.withLock { _ = ms_speaker_cal_remove_last(cal) }
    }

    /// Analyses every recording so far into a correction toward the target.
    public func analyse(target: CalibrationTarget, tiltDBPerOctave: Double = 0) throws -> SpeakerCalibration {
        try lock.withLock {
            var p = ms_speaker_cal_params()
            ms_speaker_cal_params_default(&p)
            p.target = target == .flat ? MS_SPEAKER_CAL_TARGET_FLAT : MS_SPEAKER_CAL_TARGET_IN_ROOM
            p.tilt_db_per_octave = Float(min(0.5, max(-1.5, tiltDBPerOctave)))
            let r = UnsafeMutablePointer<ms_speaker_cal_result>.allocate(capacity: 1)
            defer { r.deallocate() }
            try check(ms_speaker_cal_analyse(cal, &p, r), "Analysing the recordings")
            var correction = ms_speaker_correction()
            try check(ms_speaker_correction_from_cal(r, &correction), "Making the correction")
            var plant = ms_speaker_plant()
            try check(ms_speaker_cal_plant(r, 1, 1, &plant), "Making the canceller's speaker model")
            var c = Self.calibration(r.pointee, correction: correction, plant: plant, target: target, tilt: tiltDBPerOctave)
            var cutoff: Float = 0
            if ms_haptic_speaker_low_cutoff(r, 0, &cutoff) == MS_OK, cutoff > 0 { c.lowCutoffHz = Double(cutoff) }
            return c
        }
    }

    static func calibration(_ r: ms_speaker_cal_result, correction: ms_speaker_correction, plant: ms_speaker_plant, target: CalibrationTarget,
                            tilt: Double) -> SpeakerCalibration {
        let grid = Int(MS_SPEAKER_CAL_GRID)
        func curve<T>(_ tuple: T, row: Int) -> [Double] {
            withUnsafeBytes(of: tuple) { Array($0.bindMemory(to: Float.self)[(row * grid)..<((row + 1) * grid)]) }.map(Double.init)
        }
        func floats<T>(_ tuple: T, _ count: Int) -> [Double] {
            withUnsafeBytes(of: tuple) { Array($0.bindMemory(to: Float.self).prefix(count)) }.map(Double.init)
        }
        var c = SpeakerCalibration()
        c.channels = Int(r.channels)
        c.target = target
        c.tiltDBPerOctave = tilt
        c.recordings = Int(r.recordings)
        c.rejectedRecordings = (0..<Int(r.recordings)).filter { r.rejected_mask & (1 << UInt32($0)) != 0 }.count
        c.quality = Double(r.quality)
        c.snrDB = Double(r.snr_db)
        c.consistencyDB = Double(r.consistency_db)
        c.latencySeconds = Double(r.latency_s)
        c.gridHz = floats(r.grid_hz, grid)
        c.measuredDB = (0..<2).map { curve(r.system_db, row: $0) }
        c.targetDB = (0..<2).map { curve(r.target_db, row: $0) }
        c.correctionDB = (0..<2).map { curve(r.correction_db, row: $0) }
        c.correctedDB = (0..<2).map { curve(r.corrected_db, row: $0) }
        c.plantDB = (0..<2).map { curve(plant.magnitude_db, row: $0) }
        c.speakers = withUnsafeBytes(of: correction.channel) { raw in
            let channels = raw.bindMemory(to: ms_speaker_channel_correction.self)
            return (0..<Int(r.channels)).map { i in
                let ch = channels[i]
                let filters = withUnsafeBytes(of: ch.filters) { Array($0.bindMemory(to: ms_eq_filter.self).prefix(Int(ch.count))) }
                return SpeakerChannelCorrection(
                    filters: i < 2 ? filters.map { CalibrationFilter(kind: CalibrationFilter.Kind(rawValue: Int($0.type.rawValue)) ?? .peak,
                                                                     hz: Double($0.hz), gainDB: Double($0.gain_db), q: Double($0.q)) } : [],
                    trimDB: Double(ch.trim_db), delaySeconds: Double(ch.delay_s), inverted: ch.invert != 0)
            }
        }
        return c
    }

    /// The engine's per-speaker correction from a document's calibration.
    public static func correction(_ c: SpeakerCalibration) -> ms_speaker_correction {
        var out = ms_speaker_correction()
        withUnsafeMutableBytes(of: &out.channel) { raw in
            let channels = raw.bindMemory(to: ms_speaker_channel_correction.self)
            for (i, speaker) in c.speakers.prefix(Int(MS_SPEAKER_CAL_MAX_CHANNELS)).enumerated() {
                var ch = ms_speaker_channel_correction()
                let filters = speaker.filters.prefix(Int(MS_SPEAKER_CORRECTION_MAX_FILTERS))
                ch.count = UInt32(filters.count)
                withUnsafeMutableBytes(of: &ch.filters) { f in
                    let slots = f.bindMemory(to: ms_eq_filter.self)
                    for (j, filter) in filters.enumerated() {
                        slots[j] = ms_eq_filter(type: ms_eq_type(rawValue: UInt32(filter.kind.rawValue)), hz: Float(filter.hz),
                                                gain_db: Float(filter.gainDB), q: Float(filter.q))
                    }
                }
                ch.trim_db = Float(min(24, max(-24, speaker.trimDB)))
                ch.delay_s = Float(min(0.02, max(0, speaker.delaySeconds)))
                ch.invert = speaker.inverted ? 1 : 0
                channels[i] = ch
            }
        }
        return out
    }

    /// The canceller's speaker model from a document's calibration, or nil when it has none.
    public static func plant(_ c: SpeakerCalibration) -> ms_speaker_plant? {
        let grid = Int(MS_SPEAKER_CAL_GRID)
        guard c.plantDB.count == 2, c.plantDB.allSatisfy({ $0.count == grid }) else { return nil }
        var p = ms_speaker_plant()
        withUnsafeMutableBytes(of: &p.magnitude_db) { raw in
            let values = raw.bindMemory(to: Float.self)
            for row in 0..<2 { for i in 0..<grid { values[row * grid + i] = Float(min(6, max(-6, c.plantDB[row][i]))) } }
        }
        return p
    }
}
