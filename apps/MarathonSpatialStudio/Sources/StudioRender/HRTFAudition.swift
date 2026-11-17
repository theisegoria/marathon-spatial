import CStudioBridge
import Foundation
import StudioKit

/// Short sounds for the HRTF listening test, rendered by the library into memory. Nothing here opens a device.
public enum HRTFAudition {
    /// Three noise bursts from a direction, 1.5 m away, dry, through the named set (nil or a sphere id, HRTFSphereVariant, for the
    /// analytic sphere). Elevation is degrees above the horizontal plane. Interleaved stereo at `rate`.
    public static func render(set id: String?, azimuthDegrees: Double, elevationDegrees: Double = 0, headWidth: Double? = nil,
                              rate: Double = 48000) throws -> [Float] {
        var d = ms_engine_desc()
        ms_engine_desc_default(&d)
        d.sample_rate = Float(rate)
        d.smoothing_seconds = 0
        var engine: OpaquePointer?
        try check(ms_engine_create(&d, &engine), "Starting the audition engine")
        defer { ms_engine_destroy(engine) }

        var h: OpaquePointer?
        if let id, HRTFSphereVariant.radius(for: id) == nil, let url = HRTFCatalog.url(for: id) {
            try check(ms_hrtf_load(url.path, Float(rate), &h), "Loading the HRTF set")
        } else {
            let radius = id.flatMap(HRTFSphereVariant.radius(for:)) ?? HRTFSphereVariant.averageRadius
            try check(ms_hrtf_create_sphere(Float(radius), Float(rate), &h), "Building the sphere HRTF")
        }
        if let headWidth, (0.12...0.18).contains(headWidth) {
            var fitted: OpaquePointer?
            try check(ms_hrtf_fit_head(h, Float(headWidth), &fitted), "Fitting the HRTF set")
            ms_hrtf_release(h)
            h = fitted
        }
        try check(ms_engine_set_hrtf(engine, h), "Selecting the HRTF set")
        ms_hrtf_release(h)

        // Pink-ish noise bursts: broadband, so the pinna cues that tell front from back are all there.
        let frames = Int(rate * 1.2)
        var noise = [Float](repeating: 0, count: frames)
        var state: UInt32 = 0x1234_5678
        var low: Float = 0
        for n in 0..<frames {
            state ^= state << 13; state ^= state >> 17; state ^= state << 5
            let white = Float(Int32(bitPattern: state)) / Float(Int32.max)
            low = 0.97 * low + 0.03 * white
            let inBurst = (n % Int(rate * 0.4)) < Int(rate * 0.18)
            noise[n] = inBurst ? 0.25 * (white * 0.6 + low * 2.0) : 0
        }
        var buffer: UInt32 = 0
        try check(ms_buffer_create(engine, noise, UInt64(frames), 1, Float(rate), &buffer), "Loading the burst")
        var source: UInt32 = 0
        try check(ms_source_create(engine, &source), "Making the source")
        var p = ms_source_params()
        ms_source_params_default(&p)
        let a = azimuthDegrees * .pi / 180, e = elevationDegrees * .pi / 180
        p.position = ms_vec3(x: Float(1.5 * cos(e) * sin(a)), y: Float(1.5 * sin(e)), z: Float(-1.5 * cos(e) * cos(a)))
        p.distance_model = MS_DISTANCE_NONE.rawValue
        p.doppler = 0
        try check(ms_source_set_params(engine, source, &p), "Placing the source")
        try check(ms_source_set_buffer(engine, source, buffer, 0, 0), "Setting the burst")
        try check(ms_source_play(engine, source, 0), "Playing the burst")
        try check(ms_engine_commit(engine), "Publishing the scene")
        var out = [Float](repeating: 0, count: frames * 2)
        ms_engine_render_interleaved(engine, &out, UInt32(frames))
        return out
    }
}
