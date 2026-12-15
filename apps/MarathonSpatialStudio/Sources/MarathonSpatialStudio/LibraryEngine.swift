#if MARATHON_SPATIAL_LINKED
import CStudioBridge
import Foundation
import StudioKit
import StudioRender

/// The real engine, on the library's C API: live output around the shared `EngineInstance`.
/// The real engine, on the library's C API.
final class LibraryEngine: SpatialEngine, @unchecked Sendable {
    let status: EngineStatus
    let preferredSampleRate: Double

    private let lock = NSLock()
    private var live: EngineInstance?
    private var output: OpaquePointer?
    private var routeTimer: DispatchSourceTimer?
    private var routeSummary: String?
    private let routeQueue = DispatchQueue(label: "org.marathonspatial.studio.route")
    private var configuration: EngineConfiguration?
    private var lastTick = ContinuousClock.now

    init() {
        var rate: Float = 48000
        let found = ms_output_default_sample_rate(&rate) == MS_OK && rate > 0
        preferredSampleRate = found ? Double(rate) : 48000
        status = EngineStatus(name: "Marathon Spatial", version: String(cString: ms_version_string()), canPlay: true, canRender: true,
                              canStrike: true, hasLateReverb: true, limitation: nil)
    }

    deinit {
        routeTimer?.cancel()
        if let output {
            ms_output_stop(output)
            ms_output_destroy(output)
        }
    }

    func hrtfSets() async -> [HRTFSetInfo] {
        var out = [HRTFSetInfo(id: HRTFCatalog.sphereID, name: "Rigid sphere", detail: "Analytic head model, needs no data", licence: "Not applicable")]
        for url in HRTFCatalog.packs() {
            var h: OpaquePointer?
            guard ms_hrtf_load(url.path, 0, &h) == MS_OK, let h else { continue }
            out.append(info(id: url.lastPathComponent, h))
            ms_hrtf_release(h)
        }
        return out
    }

    private func info(id: String, _ h: OpaquePointer) -> HRTFSetInfo {
        var i = ms_hrtf_info()
        ms_hrtf_get_info(h, &i)
        func text<T>(_ tuple: T) -> String {
            withUnsafeBytes(of: tuple) { String(cString: $0.bindMemory(to: CChar.self).baseAddress!) }
        }
        return HRTFSetInfo(id: id, name: text(i.name), detail: "\(i.directions) directions, measured at \(String(format: "%.1f", i.measured_distance_m)) m", licence: text(i.licence))
    }

    func importHRTF(_ url: URL) async throws -> HRTFSetInfo {
        let scoped = url.startAccessingSecurityScopedResource()
        defer { if scoped { url.stopAccessingSecurityScopedResource() } }
        var o = ms_hrtf_import_options()
        ms_hrtf_import_options_default(&o)
        o.diffuse_field_eq = 1
        var h: OpaquePointer?
        try check(ms_hrtf_import_sofa(url.path, &o, &h), "Importing \(url.lastPathComponent)")
        defer { ms_hrtf_release(h) }
        try FileManager.default.createDirectory(at: HRTFCatalog.userDirectory, withIntermediateDirectories: true)
        let dest = HRTFCatalog.userDirectory.appendingPathComponent(url.deletingPathExtension().lastPathComponent + ".mshrtf")
        try check(ms_hrtf_save(h, dest.path), "Saving the HRTF set")
        return info(id: dest.lastPathComponent, h!)
    }

    func configure(_ c: EngineConfiguration) async throws {
        try lock.withLock {
            configuration = c
            if let instance = live, instance.canApply(c) {
                try instance.apply(c)
            } else {
                closeOutput()
                let metallib = Bundle.main.url(forResource: "acoustic_trace", withExtension: "metallib")
                let instance = try EngineInstance(rate: c.sampleRate, limiter: c.render.limiter, metallib: metallib, appleBed: c.render.output.usesAppleSpatial,
                                                  advanced: c.render.advancedSettings)
                try instance.apply(c)
                live = instance
            }
        }
    }

    // Device discovery and rebuilding never run in a render callback or on the UI clock.
    private func serviceRoute() {
        lock.withLock {
            guard let output, routeTimer != nil else { return }
            let status = ms_output_service(output)
            var route = ms_output_route_info()
            ms_output_get_route_info(output, &route)
            guard status == MS_OK, route.available != 0 else {
                routeSummary = "Output unavailable. Retrying the system route."
                return
            }
            let transport: String = switch route.device.transport {
            case MS_TRANSPORT_BUILT_IN: "Built-in"
            case MS_TRANSPORT_USB: "USB"
            case MS_TRANSPORT_BLUETOOTH: "Bluetooth"
            case MS_TRANSPORT_AIRPLAY: "AirPlay"
            case MS_TRANSPORT_HDMI: "HDMI"
            default: "Other transport"
            }
            let format = String(format: "%.0f Hz · %u ch · %.1f ms", route.device.sample_rate,
                                route.device.channels, route.total_latency_seconds * 1000)
            var detail = route.converting != 0 ? " · resampling" : ""
            if route.device.degraded_bluetooth != 0 { detail += " · possible headset call mode" }
            if configuration?.render.speakerProfile == .discreteSub && route.device.classification != MS_DEVICE_TRUE_2_1 {
                detail += " · no independent sub detected"
            }
            routeSummary = "Native · " + transport + " · " + format + detail
        }
    }

    private func closeOutput() {
        routeTimer?.cancel()
        routeTimer = nil
        routeSummary = nil
        if let output {
            ms_output_stop(output)
            ms_output_destroy(output)
        }
        output = nil
    }

    func play(from seconds: Double) async throws {
        try lock.withLock {
            guard let instance = live else { throw UnavailableEngine.Missing(reason: "The scene is still loading.") }
            closeOutput()
            var o: OpaquePointer?
            do {
                if let stage = instance.appleStage {
                    try check(ms_output_create(instance.engine, nil, &o), "Opening the Apple mixer output")
                    output = o
                    try check(ms_output_set_apple_spatial(o, stage), "Connecting Apple's spatial mixer")
                    routeSummary = "Apple spatial mixer · manual route"
                } else {
                    var config = ms_output_config()
                    ms_output_config_init(&config)
                    try check(ms_output_create_configured(instance.engine, &config, &o), "Opening the system route")
                    output = o
                }
                try instance.start(from: seconds, base: instance.framesRendered())
                let status = ms_output_start(o)
                if instance.appleStage == nil {
                    let timer = DispatchSource.makeTimerSource(queue: routeQueue)
                    timer.schedule(deadline: .now(), repeating: .milliseconds(250))
                    timer.setEventHandler { [weak self] in self?.serviceRoute() }
                    routeTimer = timer
                    timer.resume()
                    if status == MS_ERR_DEVICE || status == MS_ERR_NOT_FOUND { return }
                }
                try check(status, "Starting output")
            } catch {
                closeOutput()
                try? instance.halt()
                throw error
            }
        }
    }

    func stop() async {
        lock.withLock {
            closeOutput()
            try? live?.halt()
        }
    }

    /// Skips rather than waits while a configure holds the lock; the next tick carries the newer pose anyway.
    func update(_ frame: EngineFrame) {
        guard lock.try() else { return }
        defer { lock.unlock() }
        guard let live else { return }
        try? live.publish(frame)
        let now = ContinuousClock.now
        let elapsed = lastTick.duration(to: now)
        if elapsed >= .milliseconds(16) {
            lastTick = now
            let seconds = Double(elapsed.components.seconds) + Double(elapsed.components.attoseconds) * 1e-18
            try? live.tickAcoustics(frame, seconds: min(seconds, 0.1))
        }
        try? live.commit()
    }

    func setOutputTrim(_ gain: Double) {
        lock.withLock { try? live?.setOutputTrim(gain) }
    }

    /// On its own engine, like an export: no device, and what is playing is not touched.
    func measureLoudness(_ configuration: EngineConfiguration, _ request: RenderRequest) async throws -> Double? {
        try await Task.detached(priority: .utility) { try OfflineRender.measureLoudness(configuration, request) }.value
    }

    func measuredRoom() async -> MeasuredRoom? {
        lock.withLock { live?.measuredRoom() }
    }

    /// Untimed: stamped with the time of the call and never predicted from (the recentred pose when tracking stops).
    func setHeadOrientation(_ q: SIMD4<Float>) {
        guard lock.try() else { return }
        defer { lock.unlock() }
        if let live { ms_head_set_orientation(live.engine, ms_quat(x: q.x, y: q.y, z: q.z, w: q.w)) }
    }

    /// Timed with the sensor's host time, so the engine predicts the pose forward and counts motion-to-sound latency.
    func setHeadOrientation(_ q: SIMD4<Float>, sensorHostTime: UInt64) {
        guard lock.try() else { return }
        defer { lock.unlock() }
        live?.setHeadOrientation(q, sensorHostTime: sensorHostTime)
    }

    func headLatency() -> HeadLatencyReadout? {
        guard lock.try() else { return nil }
        defer { lock.unlock() }
        return live?.headLatency()
    }

    func resetHeadLatency() {
        lock.withLock { live?.resetHeadLatency() }
    }

    /// Waits for a configure rather than skipping: a head is sent only when it moves, so a skipped one would stay lost.
    func setTrackedHead(_ head: TrackedHeadPosition?) {
        lock.withLock { try? live?.setTrackedHead(head) }
    }

    func strike(_ strike: Strike) {
        lock.withLock { live?.strike(strike, delaySeconds: 0) }
    }

    func scrape(body: UUID, u: Double, v: Double, speedMetresPerSecond: Double, normalForceN: Double) {
        lock.withLock { live?.scrape(body: body, u: u, v: v, speed: speedMetresPerSecond, force: normalForceN) }
    }

    func endScrape(body: UUID) {
        lock.withLock { live?.endScrape(body: body) }
    }

    func meters() -> MeterFrame {
        guard lock.try() else { return MeterFrame() }
        defer { lock.unlock() }
        var frame = live?.meters() ?? MeterFrame()
        frame.routeSummary = routeSummary
        return frame
    }

    func modes(of body: UUID) async -> [BodyMode] {
        lock.withLock { live?.modes(of: body) ?? [] }
    }

    /// Its own engine instance, so an export neither opens a device nor disturbs what is playing.
    func render(_ configuration: EngineConfiguration, _ request: RenderRequest) -> AsyncThrowingStream<RenderBlock, Error> {
        AsyncThrowingStream { continuation in
            let task = Task.detached(priority: .userInitiated) {
                do {
                    try OfflineRender.run(configuration, request) { continuation.yield($0) }
                    continuation.finish()
                } catch {
                    continuation.finish(throwing: error)
                }
            }
            continuation.onTermination = { _ in task.cancel() }
        }
    }
}
#endif
