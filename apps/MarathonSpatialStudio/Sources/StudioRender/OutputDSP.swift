import CStudioBridge
import Foundation
import StudioKit

/// The library settings behind the Output section, shared by the engine and the inspector's drawings.
public enum OutputDSP {
    /// The level the mix is taken to be balanced at (a mixing room's), heard at a master volume of 0 dB.
    public static let referencePhon: Float = 83

    /// The engine's dynamics for a document's settings, or nil when they would leave the output untouched.
    public static func dynamicsParams(_ o: OutputProcessing) -> ms_dynamics_params? {
        guard o.dynamics != .off || o.loudnessTargetLUFS != nil else { return nil }
        let preset: ms_dynamics_preset = switch o.dynamics {
        case .off: MS_DYNAMICS_OFF
        case .cinematic: MS_DYNAMICS_CINEMATIC
        case .night: MS_DYNAMICS_NIGHT
        case .smallSpeakers: MS_DYNAMICS_SMALL_SPEAKERS
        }
        var p = ms_dynamics_params()
        guard ms_dynamics_params_preset(preset, &p) == MS_OK else { return nil }
        if let target = o.loudnessTargetLUFS {
            p.normalise = 1
            p.target_lufs = Float(min(-5, max(-40, target)))
        }
        return p
    }

    /// Equal-loudness compensation for a master volume in dB against the reference level.
    public static func quietListeningParams(volumeDB: Double, enabled: Bool) -> ms_loudness_comp_params {
        var p = ms_loudness_comp_params()
        ms_loudness_comp_params_default(&p)
        p.enabled = enabled ? 1 : 0
        p.reference_phon = referencePhon
        p.listening_phon = ms_loudness_comp_phon_for_volume(referencePhon, Float(volumeDB))
        return p
    }

    /// 20 Hz to 20 kHz, evenly in log frequency.
    public static func logFrequencies(count: Int = 64) -> [Double] {
        (0..<count).map { 20 * pow(1000, Double($0) / Double(max(1, count - 1))) }
    }

    /// What quiet listening does at each frequency, dB, at this master volume: the fitted filters' response once settled.
    public static func quietListeningCurve(volumeDB: Double, frequencies: [Double], sampleRate: Double = 48000) -> [Double] {
        var p = quietListeningParams(volumeDB: volumeDB, enabled: true)
        let hz = frequencies.map(Float.init)
        var db = [Float](repeating: 0, count: hz.count)
        guard ms_loudness_comp_filter_response(&p, Float(sampleRate), hz, &db, UInt32(hz.count)) == MS_OK else {
            return frequencies.map { Double(ms_loudness_comp_response(&p, Float($0))) }
        }
        return db.map(Double.init)
    }
}
