import CoreMotion
import StudioKit
import Foundation
import Observation
#if MARATHON_SPATIAL_LINKED
import CStudioBridge

private final class PoseConditioner {
    let filter: OpaquePointer?
    init() {
        var result: OpaquePointer?
        _ = ms_head_filter_create(nil, &result)
        filter = result
    }
    deinit { ms_head_filter_destroy(filter) }
}
#endif

/// Head tracking from headphones that report motion, such as AirPods Pro. The rotation goes straight to the library.
@MainActor @Observable
final class HeadTracker {
    private let manager = CMHeadphoneMotionManager()
    private var reference: CMQuaternion?
    private var latest: CMQuaternion?
    private var generation = 0
    private var lastSample: TimeInterval?
    private(set) var isLive = false
    var smoothing = false {
        didSet { resetFilter() }
    }
    #if MARATHON_SPATIAL_LINKED
    private let conditioner = PoseConditioner()
    #endif
    private func resetFilter() {
        #if MARATHON_SPATIAL_LINKED
        ms_head_filter_reset(conditioner.filter)
        #endif
    }

    func expireStalePose(engine: SpatialEngine) {
        guard let lastSample, ProcessInfo.processInfo.systemUptime - lastSample > 0.5 else { return }
        self.lastSample = nil
        reference = nil
        latest = nil
        isLive = false
        resetFilter()
        engine.setHeadOrientation(SIMD4<Float>(0, 0, 0, 1))
    }

    var isAvailable: Bool { manager.isDeviceMotionAvailable }

    func start(engine: SpatialEngine) {
        guard manager.isDeviceMotionAvailable, !manager.isDeviceMotionActive else { return }
        generation += 1
        let token = generation
        manager.startDeviceMotionUpdates(to: .main) { [weak self] motion, _ in
            guard let motion else { return }
            let q = motion.attitude.quaternion
            // CMLogItem.timestamp: seconds since the device booted, the uptime clock mach_absolute_time counts in ticks.
            let timestamp = motion.timestamp
            let measured = HostTime.ticks(uptimeSeconds: timestamp)
            MainActor.assumeIsolated {
                guard let self, token == self.generation else { return }
                self.lastSample = timestamp
                self.isLive = true
                self.latest = q
                let r = self.reference ?? q
                self.reference = r
                var result = Self.engineOrientation(Self.relative(q, to: r))
                #if MARATHON_SPATIAL_LINKED
                if self.smoothing, let filter = self.conditioner.filter {
                    let pose = ms_quat(x: result.x, y: result.y, z: result.z, w: result.w)
                    let filtered = ms_head_filter_push(filter, pose, timestamp)
                    result = SIMD4(filtered.x, filtered.y, filtered.z, filtered.w)
                }
                #endif
                engine.setHeadOrientation(result, sensorHostTime: measured)
            }
        }
    }

    func stop(engine: SpatialEngine) {
        generation += 1
        manager.stopDeviceMotionUpdates()
        lastSample = nil
        latest = nil
        isLive = false
        resetFilter()
        reference = nil
        engine.setHeadOrientation(SIMD4<Float>(0, 0, 0, 1))
    }

    /// Make the current pose straight ahead.
    func recenter() { reference = latest; resetFilter() }

    private static func relative(_ q: CMQuaternion, to r: CMQuaternion) -> CMQuaternion {
        // conjugate(r) * q
        let (ax, ay, az, aw) = (-r.x, -r.y, -r.z, r.w)
        return CMQuaternion(x: aw * q.x + ax * q.w + ay * q.z - az * q.y,
                            y: aw * q.y - ax * q.z + ay * q.w + az * q.x,
                            z: aw * q.z + ax * q.y - ay * q.x + az * q.w,
                            w: aw * q.w - ax * q.x - ay * q.y - az * q.z)
    }

    /// Core Motion's headphone frame is X right, Y forward, Z up. The library's is X right, Y up, -Z forward.
    private static func engineOrientation(_ q: CMQuaternion) -> SIMD4<Float> {
        SIMD4<Float>(Float(q.x), Float(q.z), Float(-q.y), Float(q.w))
    }
}
