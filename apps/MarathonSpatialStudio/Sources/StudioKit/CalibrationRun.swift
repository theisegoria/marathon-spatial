import Foundation
import Observation

/// The library's calibration as the run drives it: the signal, each recording, and the analysis. StudioRender's SpeakerCalibrator is
/// the real one.
public protocol CalibrationAnalysing: AnyObject, Sendable {
    var sampleRate: Double { get }
    var channels: Int { get }
    /// Interleaved over `channels`.
    var signal: [Float] { get }
    var recordingFrames: Int { get }
    func add(recording mono: [Float]) throws -> CalibrationTake
    func removeLast()
    func analyse(target: CalibrationTarget, tiltDBPerOctave: Double) throws -> SpeakerCalibration
}

/// Plays the test signal on the speakers and records the microphone at the listening seat, returning `frames` mono samples. The
/// recording must start no later than the signal. The app's recorder uses the default input and output; tests use a simulated room.
public protocol CalibrationRecorder: Sendable {
    func playAndRecord(_ interleaved: [Float], channels: Int, sampleRate: Double, frames: Int) async throws -> [Float]
}

/// One calibration from first sweep to the finished correction. Each position is one sweep of every speaker; the window holds every
/// interface sound while a sweep plays, and the step's cue plays only once the sweep has stopped.
@MainActor @Observable
public final class CalibrationRun {
    public enum Phase: Equatable, Sendable {
        case ready
        case sweeping(position: Int)
        case reading(position: Int)
        case analysing
        case finished
        case failed(String)
    }

    /// The library keeps up to nine positions; five around the seat is a good measurement.
    public static let suggestedPositions = 5
    public static let maximumPositions = 9

    public private(set) var phase = Phase.ready
    public private(set) var takes: [CalibrationTake] = []
    public private(set) var result: SpeakerCalibration?
    public var target = CalibrationTarget.inRoom
    public var tiltDBPerOctave = 0.0

    public let analyser: CalibrationAnalysing
    private let recorder: CalibrationRecorder
    private let sounds: AppSounds
    /// Holds every interface sound while the run measures; distinct from the window's own holds.
    private let owner = HoldOwner()
    private final class HoldOwner {}
    /// The measurement or analysis under way, so closing the sheet stops it.
    private var work: Task<Void, Never>?
    /// Closed: nothing more is measured, and no cue plays for work that finishes afterwards.
    private var ended = false

    public init(analyser: CalibrationAnalysing, recorder: CalibrationRecorder, sounds: AppSounds) {
        self.analyser = analyser
        self.recorder = recorder
        self.sounds = sounds
    }

    public var isBusy: Bool {
        switch phase {
        case .sweeping, .reading, .analysing: true
        default: false
        }
    }

    public var canMeasure: Bool { !isBusy && takes.count < Self.maximumPositions }
    public var canAnalyse: Bool { !isBusy && !takes.isEmpty }
    public var signalSeconds: Double { Double(analyser.signal.count / max(1, analyser.channels)) / analyser.sampleRate }

    /// Plays one sweep of every speaker and reads the recording. The sounds stay held from before the sweep starts until it has
    /// stopped; then the step's cue may play.
    public func measureNextPosition() async {
        guard canMeasure else { return }
        let position = takes.count + 1
        phase = .sweeping(position: position)
        sounds.hold(.measurement, by: owner, true)
        let recording: [Float]
        do {
            recording = try await recorder.playAndRecord(analyser.signal, channels: analyser.channels, sampleRate: analyser.sampleRate,
                                                         frames: analyser.recordingFrames)
        } catch {
            sounds.hold(.measurement, by: owner, false)
            if error is CancellationError || ended { phase = .ready } else { fail(error) }
            return
        }
        // The sweep has stopped here: the recorder returns only once playback and recording are over.
        sounds.hold(.measurement, by: owner, false)
        phase = .reading(position: position)
        let analyser = analyser
        do {
            let take = try await Task.detached(priority: .userInitiated) { try analyser.add(recording: recording) }.value
            guard !ended else { return }
            takes.append(take)
            result = nil
            phase = .ready
            sounds.play(.calibrationStepDone)
        } catch {
            fail(error)
        }
    }

    /// Forgets the last position, to measure it again.
    public func redoLastPosition() {
        guard !isBusy, !takes.isEmpty else { return }
        analyser.removeLast()
        takes.removeLast()
        result = nil
        phase = .ready
    }

    /// Analyses every position so far into the correction.
    public func analyse() async {
        guard canAnalyse else { return }
        phase = .analysing
        let analyser = analyser, target = target, tilt = tiltDBPerOctave
        do {
            result = try await Task.detached(priority: .userInitiated) { try analyser.analyse(target: target, tiltDBPerOctave: tilt) }.value
            guard !ended else { return }
            phase = .finished
            sounds.play(.calibrationComplete)
        } catch {
            fail(error)
        }
    }

    /// Starts the next position from a button; `measureNextPosition` is the same, awaited.
    public func startMeasuring() {
        guard canMeasure, work == nil else { return }
        work = Task { await measureNextPosition(); work = nil }
    }

    public func startAnalysis() {
        guard canAnalyse, work == nil else { return }
        work = Task { await analyse(); work = nil }
    }

    /// The run is over (closed or cancelled): a sweep under way stops, nothing it held keeps the sounds quiet, and no cue follows.
    public func end() {
        ended = true
        work?.cancel()
        sounds.release(owner)
        if isBusy { phase = .ready }
    }

    private func fail(_ error: Error) {
        phase = .failed(error.localizedDescription)
        sounds.play(.error)
    }
}
