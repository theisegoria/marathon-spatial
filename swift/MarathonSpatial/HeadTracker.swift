import CMarathonSpatial
import CoreMotion
import Foundation
import simd

/// Core Motion is optional. The host app needs NSMotionUsageDescription.
/// A listener without fresh motion stays at the neutral orientation.
public final class HeadTracker: @unchecked Sendable {
    private let manager = CMHeadphoneMotionManager()
    private let queue = OperationQueue()
    private let engine: SpatialEngine
    private let lock = NSLock()
    private let filter: OpaquePointer?
    private var generation: UInt64 = 0
    private var lastSample: TimeInterval?
    private var requested = false
    private let ticksPerNanosecond: Double = {
        var info = mach_timebase_info_data_t()
        mach_timebase_info(&info)
        return Double(info.denom) / Double(info.numer)
    }()

    public init(engine: SpatialEngine, smoothing: Bool = false) {
        self.engine = engine
        var p = ms_head_filter_params()
        ms_head_filter_params_default(&p)
        p.smoothing = smoothing ? 1 : 0
        var created: OpaquePointer?
        _ = ms_head_filter_create(&p, &created)
        filter = created
        queue.maxConcurrentOperationCount = 1
        queue.qualityOfService = .userInteractive
    }

    deinit { manager.stopDeviceMotionUpdates(); ms_head_filter_destroy(filter) }

    public var isAvailable: Bool { manager.isDeviceMotionAvailable && filter != nil }
    public var isTracking: Bool {
        lock.withLock {
            guard requested, let lastSample else { return false }
            return ProcessInfo.processInfo.systemUptime - lastSample < 0.5
        }
    }

    public func start() {
        guard isAvailable else { stop(); return }
        lock.withLock {
            guard !requested else { return }
            requested = true
            generation &+= 1
            let token = generation
            manager.startDeviceMotionUpdates(to: queue) { [weak self] motion, _ in
                guard let self else { return }
                self.lock.withLock {
                    guard self.requested, self.generation == token else { return }
                    guard let motion else { self.resetPose(); return }
                    let q = motion.attitude.quaternion
                    let pose = ms_quat(x: Float(q.x), y: Float(q.z), z: Float(-q.y), w: Float(q.w))
                    var result = ms_head_filter_push(self.filter, pose, motion.timestamp)
                    if self.lastSample == nil {
                        ms_head_filter_recenter(self.filter)
                        result = ms_quat(x: 0, y: 0, z: 0, w: 1)
                    }
                    let ticks = UInt64(max(motion.timestamp, 0) * 1e9 * self.ticksPerNanosecond)
                    self.lastSample = motion.timestamp
                    ms_head_set_orientation_at(self.engine.handle, result, ticks)
                }
            }
            checkFreshness(token)
        }
    }

    private func checkFreshness(_ token: UInt64) {
        DispatchQueue.global(qos: .utility).asyncAfter(deadline: .now() + .milliseconds(250)) { [weak self] in
            guard let self else { return }
            self.lock.withLock {
                guard self.requested && token == self.generation else { return }
                if let sample = self.lastSample, ProcessInfo.processInfo.systemUptime - sample >= 0.5 {
                    self.resetPose()
                }
                self.checkFreshness(token)
            }
        }
    }

    public func recentre() { lock.withLock { ms_head_filter_recenter(filter) } }

    private func resetPose() {
        lastSample = nil
        ms_head_filter_reset(filter)
        engine.setHeadOrientation(simd_quatf(ix: 0, iy: 0, iz: 0, r: 1))
    }

    public func stop() {
        lock.withLock {
            generation &+= 1
            requested = false
            manager.stopDeviceMotionUpdates()
            resetPose()
        }
    }
}
