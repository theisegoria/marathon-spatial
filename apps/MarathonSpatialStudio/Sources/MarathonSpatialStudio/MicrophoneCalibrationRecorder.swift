import AVFAudio
import StudioKit

/// Plays a calibration signal on the default output and records the default input at the same time (AVAudioEngine: an
/// AVAudioPlayerNode into the output with connectNode(_:to:format:) and playAudio(), a tap on inputNode). Asks for microphone access first
/// (AVAudioApplication.requestRecordPermission()). Only a calibration the user starts reaches it; tests use a simulated room.
struct MicrophoneCalibrationRecorder: CalibrationRecorder {
    struct Failure: LocalizedError {
        var errorDescription: String?
    }

    /// The default input's rate, which the signal must be made at; nil with no input. Reading it sets up the input unit but starts
    /// nothing.
    static func inputSampleRate() -> Double? {
        let rate = AVAudioEngine().inputNode.inputFormat(forBus: 0).sampleRate
        return rate > 0 ? rate : nil
    }

    func playAndRecord(_ interleaved: [Float], channels: Int, sampleRate: Double, frames: Int) async throws -> [Float] {
        guard await AVAudioApplication.requestRecordPermission() else {
            throw Failure(errorDescription: "Microphone access is off for Marathon Spatial Studio. Turn it on in System Settings, Privacy & Security, Microphone.")
        }
        let engine = AVAudioEngine()
        let input = engine.inputNode
        let inFormat = input.inputFormat(forBus: 0)
        guard inFormat.sampleRate == sampleRate, inFormat.channelCount > 0 else {
            throw Failure(errorDescription: "The microphone changed while measuring. Start the calibration again.")
        }
        let outChannels = engine.outputNode.outputFormat(forBus: 0).channelCount
        guard outChannels >= AVAudioChannelCount(channels) else {
            throw Failure(errorDescription: "The output has \(outChannels) channels, so it cannot play a subwoofer's sweep. Measure as 2.0.")
        }
        guard let format = AVAudioFormat(standardFormatWithSampleRate: sampleRate, channels: AVAudioChannelCount(channels)),
              let buffer = AVAudioPCMBuffer(pcmFormat: format, frameCapacity: AVAudioFrameCount(interleaved.count / channels)),
              let planes = buffer.floatChannelData else {
            throw Failure(errorDescription: "Could not prepare the calibration signal.")
        }
        let signalFrames = interleaved.count / channels
        buffer.frameLength = AVAudioFrameCount(signalFrames)
        for c in 0..<channels { for f in 0..<signalFrames { planes[c][f] = interleaved[f * channels + c] } }

        let player = AVAudioPlayerNode()
        engine.attach(player)
        // Straight to the output for a subwoofer's third channel; through the mixer (which keeps 2 channels as they are) otherwise.
        try engine.connectNode(player, to: channels > 2 ? engine.outputNode : engine.mainMixerNode, format: format)

        let taken = Recording(capacity: frames)
        // installAudioTap(onBus:bufferSize:format:tapProvider:): read-only, Sendable buffers; about 170 ms each.
        try input.installAudioTap(onBus: 0, bufferSize: 8192, format: inFormat) { pcm, _ in
            guard case .float(let span) = pcm.channelData(0) else { return }
            let stride = max(1, pcm.stride), count = pcm.frameLength
            span.withUnsafeBufferPointer { taken.append($0, stride: stride, frames: count) }
        }
        defer {
            player.stop()
            input.removeTap(onBus: 0)
            engine.stop()
        }
        engine.prepare()
        try engine.start()
        // The tap runs before the sweep starts, as the analysis needs.
        try Self.start(player, buffer)
        let deadline = ContinuousClock.now + .seconds(Double(frames) / sampleRate + 3)
        while taken.count < frames {
            try Task.checkCancellation()
            guard ContinuousClock.now < deadline else { throw Failure(errorDescription: "The microphone stopped delivering sound.") }
            try await Task.sleep(for: .milliseconds(50))
        }
        return taken.samples(frames)
    }
}

extension MicrophoneCalibrationRecorder {
    /// Queues the whole signal and starts it; the recording loop, not a completion handler, decides when it is over.
    fileprivate static func start(_ player: AVAudioPlayerNode, _ buffer: AVAudioPCMBuffer) throws {
        player.scheduleBuffer(buffer, at: nil, options: [], completionHandler: nil)
        try player.playAudio()
    }
}

/// The microphone's samples as the tap delivers them, on the audio thread.
private final class Recording: @unchecked Sendable {
    private let lock = NSLock()
    private var buffer: [Float]

    init(capacity: Int) { buffer = []; buffer.reserveCapacity(capacity) }

    /// The first channel of `frames` frames, `stride` samples apart (1 when deinterleaved).
    func append(_ samples: UnsafeBufferPointer<Float>, stride: Int, frames: Int) {
        lock.withLock {
            for i in 0..<frames where i * stride < samples.count { buffer.append(samples[i * stride]) }
        }
    }
    var count: Int { lock.withLock { buffer.count } }
    func samples(_ frames: Int) -> [Float] { lock.withLock { Array(buffer.prefix(frames)) } }
}
