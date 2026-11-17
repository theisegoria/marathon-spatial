import CoreHaptics
import GameController
import StudioKit

/// Plays a haptic take on a connected game controller, each hand's pattern on its own grip, through Core Haptics engines the
/// controller provides (GCDeviceHaptics.createEngine(withLocality:)). Only when the user asks; nothing runs otherwise.
@MainActor
final class ControllerFeel {
    private var engines: [CHHapticEngine] = []

    /// The connected controller that has haptics, if any.
    var controllerName: String? { controller?.vendorName }
    private var controller: GCController? { GCController.controllers().first { $0.haptics != nil } }

    /// `hits` are the take's hits after the project's edits; both grips tap on each.
    func play(_ take: HapticTake, hits: [HapticHit]? = nil) throws {
        stop()
        guard let haptics = controller?.haptics else { throw FeelError.noController }
        let localities = haptics.supportedLocalities
        let pairs: [(GCHapticsLocality, [Float])] = localities.contains(.leftHandle) && localities.contains(.rightHandle)
            ? [(.leftHandle, take.left), (.rightHandle, take.right)]
            : [(.default, zip(take.left, take.right).map { abs($0) >= abs($1) ? $0 : $1 })]
        for (locality, samples) in pairs {
            guard let engine = haptics.createEngine(withLocality: locality) else { continue }
            try engine.start()
            let hand = HapticTake(sampleRate: take.sampleRate, sound: [], left: samples, right: samples, onsets: 0)
            try engine.playPattern(from: HapticPattern.ahapData(hand, transients: hits))
            engines.append(engine)
        }
        if engines.isEmpty { throw FeelError.noController }
    }

    func stop() {
        for engine in engines { engine.stop() }
        engines.removeAll()
    }

    enum FeelError: Error, LocalizedError {
        case noController
        var errorDescription: String? { "Connect a controller with haptics, such as a DualSense, to feel this." }
    }
}

#if STUDIO_TACTILE
import Tactile

/// Streams a haptic take's own vibration to a DualSense's voice coils through the DualSense adaptor (Tactile), at 3 kHz over
/// Bluetooth, exactly as the game sends it. Needs Input Monitoring permission; asks for it the first time.
@MainActor
final class PadFeel {
    private var manager: ControllerManager?
    private var task: Task<Void, Never>?

    enum PadError: Error, LocalizedError {
        case permission, noPad
        var errorDescription: String? {
            switch self {
            case .permission: "Allow Input Monitoring for Marathon Spatial Studio in System Settings, Privacy & Security, then try again."
            case .noPad: "No DualSense found. Pair it over Bluetooth and try again."
            }
        }
    }

    func play(_ take: HapticTake) async throws {
        stop()
        if InputMonitoringPermission.status != .granted, !InputMonitoringPermission.request() { throw PadError.permission }
        let manager = self.manager ?? ControllerManager()
        self.manager = manager
        manager.start()
        guard let pad = await manager.firstController(timeout: .seconds(3)) else { throw PadError.noPad }
        try await pad.startHaptics()
        let samples = take.interleaved3k()
        task = Task {
            var at = 0
            while at < samples.count, !Task.isCancelled {
                let room = pad.haptics.stream.availableToWrite & ~1
                if room > 0 {
                    let n = min(room, samples.count - at)
                    at += samples[at..<(at + n)].withUnsafeBufferPointer { pad.haptics.stream.write($0) }
                }
                try? await Task.sleep(for: .milliseconds(10))
            }
            try? await Task.sleep(for: .milliseconds(200))
            await pad.stopHaptics()
        }
    }

    func stop() {
        task?.cancel()
        task = nil
    }
}
#endif
