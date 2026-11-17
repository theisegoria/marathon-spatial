import CStudioBridge
import Foundation
import StudioKit

/// The library's room matching (marathon_spatial_room.h) for the headphone room floor.
public enum RoomMatch {
    /// The library's description of a listening room, or nil when it has none (an unknown preset).
    public static func descriptor(_ room: ListeningRoom) -> ms_room_descriptor? {
        var d = ms_room_descriptor()
        switch room.kind {
        case .recording:
            guard let r = room.recording else { return nil }
            d.rt60_seconds = Float(r.rt60Seconds)
            d.drr_db = Float(r.drrDB)
            d.early_density = Float(r.earlyDensity)
            d.brightness = Float(r.brightness)
            d.volume_m3 = Float(r.volumeM3)
            return d
        default:
            guard ms_room_descriptor_preset(preset(room.kind), &d) == MS_OK else { return nil }
            return d
        }
    }

    static func preset(_ kind: ListeningRoomKind) -> ms_room_preset {
        switch kind {
        case .treatedStudio: MS_ROOM_PRESET_TREATED_STUDIO
        case .livingRoom: MS_ROOM_PRESET_LIVING_ROOM
        case .bedroom: MS_ROOM_PRESET_BEDROOM
        case .office: MS_ROOM_PRESET_OFFICE
        case .largeRoom: MS_ROOM_PRESET_LARGE_ROOM
        case .recording: MS_ROOM_PRESET_DEFAULT
        }
    }

    /// The floor's parameters for a room; head tracking takes the drier DRR the library's rule gives.
    public static func floorParams(_ room: ListeningRoom, headTracked: Bool) -> ms_room_floor_params? {
        guard var d = descriptor(room) else { return nil }
        var p = ms_room_floor_params()
        ms_room_floor_params_default(&p)
        guard ms_room_floor_params_from_room(&d, headTracked ? 1 : 0, &p) == MS_OK else { return nil }
        return p
    }

    /// The octave centres the floor's coherence is given at.
    public static var coherenceHz: [Float] {
        withUnsafeBytes(of: ms_room_coherence_hz) { Array($0.bindMemory(to: Float.self).prefix(Int(MS_ROOM_COHERENCE_BANDS))) }
    }

    public struct FitError: LocalizedError {
        public var errorDescription: String?
    }

    /// Reads a room from a recorded impulse response (one channel). Not real time: the library allocates.
    public static func fit(samples: [Float], rate: Double, name: String) throws -> RoomRecordingFit {
        var a = ms_room_ir_analysis()
        var d = ms_room_descriptor()
        let status = samples.withUnsafeBufferPointer { ms_room_floor_fit_from_ir($0.baseAddress, UInt32($0.count), Float(rate), &a, &d) }
        guard status == MS_OK else {
            throw FitError(errorDescription: "That recording does not read as a room's impulse response: it needs at least 0.3 s with a clear decay of 25 dB.")
        }
        return RoomRecordingFit(name: name, rt60Seconds: Double(a.rt60_seconds), t20Seconds: Double(a.t20_seconds), t30Seconds: Double(a.t30_seconds),
                                edtSeconds: Double(a.edt_seconds), drrDB: Double(a.drr_db), brightness: Double(a.brightness),
                                earlyDensity: Double(d.early_density), volumeM3: Double(d.volume_m3))
    }

    /// The library's latency statistics as the inspector shows them.
    public static func readout(_ s: ms_head_latency) -> HeadLatencyReadout {
        HeadLatencyReadout(lastMs: Double(s.last_ms), meanMs: Double(s.mean_ms), p95Ms: Double(s.p95_ms), maxMs: Double(s.max_ms),
                           poseAgeMs: Double(s.pose_age_ms), renderToEarMs: Double(s.render_to_ear_ms),
                           predictionMs: Double(s.prediction_ms), blocks: s.blocks)
    }
}
