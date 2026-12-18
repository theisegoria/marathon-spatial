import CMarathonSpatial
import CMarathonSpatialOutput
import Foundation
import simd

/// A failed call into the library.
public struct SpatialError: Error, LocalizedError, Equatable {
    public let status: Int32
    public var errorDescription: String? { String(cString: ms_status_string(ms_status(rawValue: status))) }
}

@inline(__always)
private func check(_ status: ms_status) throws {
    if status != MS_OK { throw SpatialError(status: status.rawValue) }
}

@inline(__always)
private func vec(_ v: SIMD3<Float>) -> ms_vec3 { ms_vec3(x: v.x, y: v.y, z: v.z) }

/// A finished HRTF set. It is immutable and may serve several engines.
public final class HRTF: @unchecked Sendable {
    let handle: OpaquePointer

    private init(handle: OpaquePointer) { self.handle = handle }
    deinit { ms_hrtf_release(handle) }

    /// A cooked .mshrtf pack. Pass the engine's rate to resample while loading.
    public convenience init(contentsOf url: URL, sampleRate: Float = 0) throws {
        var result: OpaquePointer?
        try check(url.withUnsafeFileSystemRepresentation { ms_hrtf_load($0, sampleRate, &result) })
        self.init(handle: result!)
    }

    /// A user's AES69 SOFA file of type SimpleFreeFieldHRIR. Takes a moment; call it off the main thread.
    public convenience init(sofa url: URL, sampleRate: Float = 0, diffuseFieldEqualised: Bool = true) throws {
        var options = ms_hrtf_import_options()
        ms_hrtf_import_options_default(&options)
        options.sample_rate = sampleRate
        options.diffuse_field_eq = diffuseFieldEqualised ? 1 : 0
        var result: OpaquePointer?
        try check(url.withUnsafeFileSystemRepresentation { ms_hrtf_import_sofa($0, &options, &result) })
        self.init(handle: result!)
    }

    /// The analytic rigid sphere. Needs no data.
    public static func sphere(headRadius: Float = 0.0875, sampleRate: Float = 48000) throws -> HRTF {
        var result: OpaquePointer?
        try check(ms_hrtf_create_sphere(headRadius, sampleRate, &result))
        return HRTF(handle: result!)
    }

    public struct Info: Sendable, Equatable {
        public let name: String, licence: String
        public let sampleRate: Float, headRadius: Float, measuredDistance: Float
        public let directions: Int, taps: Int
    }

    public var info: Info {
        var i = ms_hrtf_info()
        ms_hrtf_get_info(handle, &i)
        let string: (UnsafeRawPointer) -> String = { String(cString: $0.assumingMemoryBound(to: CChar.self)) }
        return Info(name: withUnsafeBytes(of: &i.name) { string($0.baseAddress!) },
                    licence: withUnsafeBytes(of: &i.licence) { string($0.baseAddress!) },
                    sampleRate: i.sample_rate, headRadius: i.head_radius_m, measuredDistance: i.measured_distance_m,
                    directions: Int(i.directions), taps: Int(i.taps))
    }

    public func save(to url: URL) throws {
        try check(url.withUnsafeFileSystemRepresentation { ms_hrtf_save(handle, $0) })
    }
}

public typealias SourceParameters = ms_source_params
public typealias ReflectionTap = ms_reflection_tap
public typealias OctaveReflectionTap = ms_reflection_tap_octave

/// The spatial engine. Setters write a working copy and `commit()` publishes it to the render side as one snapshot.
/// All setters may be called from any thread. One thread at a time renders.
public final class SpatialEngine: @unchecked Sendable {
    public struct Configuration: Sendable {
        public var description: ms_engine_desc
        public init(sampleRate: Float = 48000, blockFrames: UInt32 = 128, maxSources: UInt32 = 256, maxDirectVoices: UInt32 = 64,
                    ambisonicOrder: UInt32 = 3, limiter: Bool = true) {
            var d = ms_engine_desc()
            ms_engine_desc_default(&d)
            d.sample_rate = sampleRate
            d.block_frames = blockFrames
            d.max_sources = maxSources
            d.max_hrtf_voices = maxDirectVoices
            d.ambisonic_order = ambisonicOrder
            d.limiter = limiter ? 1 : 0
            description = d
        }
    }

    public struct Source: Hashable, Sendable { public let id: ms_source }
    public struct Buffer: Hashable, Sendable { public let id: ms_buffer }
    public struct Bus: Hashable, Sendable {
        public let id: ms_bus
        public static let master = Bus(id: 1)
    }
    public struct Bed: Hashable, Sendable { public let id: ms_bed }

    let handle: OpaquePointer
    private var hrtf: HRTF?

    public init(_ configuration: Configuration = Configuration()) throws {
        var d = configuration.description
        var result: OpaquePointer?
        try check(ms_engine_create(&d, &result))
        handle = result!
    }

    deinit { ms_engine_destroy(handle) }

    public var sampleRate: Float { ms_engine_sample_rate(handle) }
    public var blockFrames: UInt32 { ms_engine_block_frames(handle) }

    public func commit() throws { try check(ms_engine_commit(handle)) }

    /// Apply on the control thread. Commit after setting any overrides.
    public func apply(_ profile: OutputProfile, cancellation: Bool = false) throws {
        var p = try profile.settings()
        p.crosstalk.enabled = cancellation ? 1 : 0
        try check(ms_engine_apply_output_profile(handle, &p))
    }

    public func setQuietListening(volumeDB: Float?) throws {
        guard let volumeDB else { return try check(ms_engine_set_loudness_comp(handle, nil)) }
        var p = ms_loudness_comp_params()
        ms_loudness_comp_params_default(&p)
        p.listening_phon = ms_loudness_comp_phon_for_volume(p.reference_phon, volumeDB)
        try check(ms_engine_set_loudness_comp(handle, &p))
    }

    public func setVirtualizer(on stereoBus: Bus, angle: Float? = 30, roomMix: Float = 0.25) throws {
        guard let angle else { return try check(ms_engine_set_virtualizer(handle, stereoBus.id, nil)) }
        var p = ms_virtualizer_params()
        ms_virtualizer_params_default(&p)
        p.angle_degrees = angle
        p.room_mix = roomMix
        try check(ms_engine_set_virtualizer(handle, stereoBus.id, &p))
    }

    public func setRoomFloor(_ parameters: ms_room_floor_params?) throws {
        guard var parameters else { return try check(ms_engine_set_room_floor(handle, nil)) }
        try check(ms_engine_set_room_floor(handle, &parameters))
    }

    public func setVirtualBass(_ parameters: ms_virtual_bass_params?) throws {
        guard var parameters else { return try check(ms_engine_set_virtual_bass(handle, nil)) }
        try check(ms_engine_set_virtual_bass(handle, &parameters))
    }

    public func setHeadphoneEQ(_ parameters: ms_output_eq?) throws {
        guard var parameters else { return try check(ms_engine_set_output_eq(handle, nil)) }
        try check(ms_engine_set_output_eq(handle, &parameters))
    }

    public func setSpeakerCorrection(_ parameters: ms_speaker_correction?) throws {
        guard var parameters else { return try check(ms_engine_set_speaker_correction(handle, nil)) }
        try check(ms_engine_set_speaker_correction(handle, &parameters))
    }

    public func setDynamics(_ parameters: ms_dynamics_params?) throws {
        guard var parameters else { return try check(ms_engine_set_dynamics(handle, nil)) }
        try check(ms_engine_set_dynamics(handle, &parameters))
    }

    public func setHeadPrediction(enabled: Bool) throws {
        var p = ms_head_prediction()
        ms_head_prediction_default(&p)
        p.enabled = enabled ? 1 : 0
        try check(ms_engine_set_head_prediction(handle, &p))
    }

    public func setHRTF(_ set: HRTF) throws {
        try check(ms_engine_set_hrtf(handle, set.handle))
        hrtf = set
    }

    public func setListener(position: SIMD3<Float>, velocity: SIMD3<Float> = .zero, forward: SIMD3<Float>, up: SIMD3<Float>) throws {
        try check(ms_listener_set_pose(handle, vec(position), vec(velocity), vec(forward), vec(up)))
    }

    /// Head orientation relative to the listener pose. Takes effect at the next block, with no commit.
    public func setHeadOrientation(_ q: simd_quatf) {
        ms_head_set_orientation(handle, ms_quat(x: q.imag.x, y: q.imag.y, z: q.imag.z, w: q.real))
    }

    /// Head orientation with the host time (mach_absolute_time ticks) its sensor measured it, so the engine can measure motion-to-sound
    /// latency and predict the orientation forward by it.
    public func setHeadOrientation(_ q: simd_quatf, sensorHostTime: UInt64) {
        ms_head_set_orientation_at(handle, ms_quat(x: q.imag.x, y: q.imag.y, z: q.imag.z, w: q.real), sensorHostTime)
    }

    /// Motion-to-sound latency of head orientation: last, mean, 95th percentile and maximum, in milliseconds.
    public var headLatency: ms_head_latency {
        var stats = ms_head_latency()
        _ = ms_engine_get_head_latency(handle, &stats)
        return stats
    }

    public func makeBuffer(interleaved samples: [Float], channels: UInt32, sampleRate: Float) throws -> Buffer {
        var id: ms_buffer = 0
        try samples.withUnsafeBufferPointer {
            try check(ms_buffer_create(handle, $0.baseAddress, UInt64(samples.count) / UInt64(channels), channels, sampleRate, &id))
        }
        return Buffer(id: id)
    }

    /// Decodes any file Core Audio reads, on the calling thread.
    public func makeBuffer(contentsOf url: URL) throws -> Buffer {
        var id: ms_buffer = 0
        try check(url.withUnsafeFileSystemRepresentation { ms_buffer_load_file(handle, $0, &id) })
        return Buffer(id: id)
    }

    public func destroy(_ buffer: Buffer) throws { try check(ms_buffer_destroy(handle, buffer.id)) }

    public func makeSource() throws -> Source {
        var id: ms_source = 0
        try check(ms_source_create(handle, &id))
        return Source(id: id)
    }

    public func destroy(_ source: Source) throws { try check(ms_source_destroy(handle, source.id)) }

    public static var defaultSourceParameters: SourceParameters {
        var p = ms_source_params()
        ms_source_params_default(&p)
        return p
    }

    public func set(_ source: Source, parameters: SourceParameters) throws {
        var p = parameters
        try check(ms_source_set_params(handle, source.id, &p))
    }

    public func set(_ source: Source, position: SIMD3<Float>, velocity: SIMD3<Float> = .zero) throws {
        try check(ms_source_set_pose(handle, source.id, vec(position), vec(velocity)))
    }

    public func attach(_ buffer: Buffer, to source: Source, channel: UInt32 = 0, loop: Bool = false) throws {
        try check(ms_source_set_buffer(handle, source.id, buffer.id, channel, loop ? 1 : 0))
    }

    /// Pulls mono frames on the render side. The callback must not allocate, lock or block.
    public func attach(callback: @escaping ms_source_callback, user: UnsafeMutableRawPointer?, to source: Source) throws {
        try check(ms_source_set_callback(handle, source.id, callback, user))
    }

    public func play(_ source: Source, atFrame frame: UInt64 = 0) throws { try check(ms_source_play(handle, source.id, frame)) }
    public func stop(_ source: Source) throws { try check(ms_source_stop(handle, source.id)) }
    public func seek(_ source: Source, toFrame frame: Double) throws { try check(ms_source_seek(handle, source.id, frame)) }

    /// Early reflections in three bands, for a source holding a direct voice: the legacy path.
    public func setReflections(_ taps: [ReflectionTap], for source: Source) throws {
        try taps.withUnsafeBufferPointer { try check(ms_source_set_reflections(handle, source.id, $0.baseAddress, UInt32(taps.count))) }
    }

    /// Early reflections in eight octave bands, 62.5 Hz to 8 kHz, for any spatial source, direct or shared: the path for new code.
    /// The first call allocates the source's band history (about 256 KiB) on this thread. Needs an ambisonic order of 1 or more.
    public func setReflections(_ taps: [OctaveReflectionTap], for source: Source) throws {
        try taps.withUnsafeBufferPointer { try check(ms_source_set_reflections_octave(handle, source.id, $0.baseAddress, UInt32(taps.count))) }
    }

    public func state(of source: Source) throws -> ms_source_state {
        var s = ms_source_state()
        try check(ms_source_get_state(handle, source.id, &s))
        return s
    }

    public func makeBed() throws -> Bed {
        var id: ms_bed = 0
        try check(ms_bed_create(handle, &id))
        return Bed(id: id)
    }

    public func destroy(_ bed: Bed) throws { try check(ms_bed_destroy(handle, bed.id)) }
    public func attach(_ buffer: Buffer, to bed: Bed, loop: Bool = true) throws { try check(ms_bed_set_buffer(handle, bed.id, buffer.id, loop ? 1 : 0)) }
    public func setGain(_ gain: Float, of bed: Bed) throws { try check(ms_bed_set_gain(handle, bed.id, gain)) }
    public func setOrientation(_ q: simd_quatf, of bed: Bed, headLocked: Bool = false) throws {
        try check(ms_bed_set_orientation(handle, bed.id, ms_quat(x: q.imag.x, y: q.imag.y, z: q.imag.z, w: q.real), headLocked ? 1 : 0))
    }
    public func play(_ bed: Bed, atFrame frame: UInt64 = 0) throws { try check(ms_bed_play(handle, bed.id, frame)) }
    public func stop(_ bed: Bed) throws { try check(ms_bed_stop(handle, bed.id)) }

    public func makeBus(parent: Bus = .master) throws -> Bus {
        var id: ms_bus = 0
        try check(ms_bus_create(handle, parent.id, &id))
        return Bus(id: id)
    }

    public func setGain(_ gain: Float, of bus: Bus) throws { try check(ms_bus_set_gain(handle, bus.id, gain)) }
    public func setFilter(highpass: Float, lowpass: Float, of bus: Bus) throws { try check(ms_bus_set_filter(handle, bus.id, highpass, lowpass)) }
    public func setProcessor(_ processor: ms_bus_processor?, user: UnsafeMutableRawPointer?, of bus: Bus) throws {
        try check(ms_bus_set_processor(handle, bus.id, processor, user))
    }

    /// Renders into memory. This is the same entry the live output calls, so an offline render is the live result.
    @discardableResult
    public func render(left: UnsafeMutablePointer<Float>, right: UnsafeMutablePointer<Float>, frames: UInt32) -> UInt64 {
        ms_engine_render(handle, left, right, frames)
    }

    /// Convenience offline render into interleaved stereo.
    public func renderInterleaved(frames: Int) -> [Float] {
        var out = [Float](repeating: 0, count: frames * 2)
        out.withUnsafeMutableBufferPointer { _ = ms_engine_render_interleaved(handle, $0.baseAddress, UInt32(frames)) }
        return out
    }

    public var stats: ms_engine_stats {
        var s = ms_engine_stats()
        ms_engine_get_stats(handle, &s)
        return s
    }

    public var operationCounts: ms_op_counts {
        var c = ms_op_counts()
        ms_engine_get_op_counts(handle, &c)
        return c
    }
}

public enum OutputProfile: CaseIterable, Sendable {
    case headphones, builtIn, deskStereo, externalSub, discreteSub

    public func settings() throws -> ms_output_profile {
        let kind: ms_output_profile_kind = switch self {
        case .headphones: MS_PROFILE_HEADPHONES
        case .builtIn: MS_PROFILE_BUILT_IN
        case .deskStereo: MS_PROFILE_DESK_STEREO
        case .externalSub: MS_PROFILE_EXTERNAL_SUB
        case .discreteSub: MS_PROFILE_DISCRETE_2_1
        }
        var profile = ms_output_profile()
        try check(ms_output_profile_init(kind, &profile))
        return profile
    }
}

public enum RoutingPolicy: Sendable { case automatic, native, phase }

/// Live output on a Core Audio device. Creating one binds to the device; only `start()` makes it run.
public final class SpatialOutput: @unchecked Sendable {
    private let handle: OpaquePointer
    private let engine: SpatialEngine
    private let lock = NSLock()

    /// Pass a policy to opt into recovery. Service on a background control queue every 250 ms.
    /// PHASE will throw unsupported until it passes full hardware and processing validation.
    public init(engine: SpatialEngine, policy: RoutingPolicy, deviceUID: String? = nil, convertRate: Bool = true) throws {
        var config = ms_output_config()
        ms_output_config_init(&config)
        config.policy = switch policy {
        case .automatic: MS_OUTPUT_AUTOMATIC
        case .native: MS_OUTPUT_FORCE_NATIVE
        case .phase: MS_OUTPUT_FORCE_PHASE
        }
        config.allow_sample_rate_conversion = convertRate ? 1 : 0
        var result: OpaquePointer?
        if let deviceUID {
            try deviceUID.withCString { uid in
                config.device_uid = uid
                try check(ms_output_create_configured(engine.handle, &config, &result))
            }
        } else {
            try check(ms_output_create_configured(engine.handle, &config, &result))
        }
        self.engine = engine
        handle = result!
    }

    public func service() throws {
        try lock.withLock { try check(ms_output_service(handle)) }
    }

    public var route: ms_output_route_info {
        lock.withLock {
            var info = ms_output_route_info()
            ms_output_get_route_info(handle, &info)
            return info
        }
    }

    public static func defaultDeviceSampleRate() throws -> Float {
        var rate: Float = 0
        try check(ms_output_default_sample_rate(&rate))
        return rate
    }

    /// `deviceUID` nil means the default output device. The engine must already run at the device's rate.
    public init(engine: SpatialEngine, deviceUID: String? = nil) throws {
        var result: OpaquePointer?
        if let deviceUID {
            try check(deviceUID.withCString { ms_output_create(engine.handle, $0, &result) })
        } else {
            try check(ms_output_create(engine.handle, nil, &result))
        }
        handle = result!
        self.engine = engine
    }

    deinit { ms_output_destroy(handle) }

    public func start() throws { try lock.withLock { try check(ms_output_start(handle)) } }
    public func stop() throws { try lock.withLock { try check(ms_output_stop(handle)) } }

    public var stats: ms_output_stats {
        var s = ms_output_stats()
        lock.withLock { ms_output_get_stats(handle, &s) }
        return s
    }
}
