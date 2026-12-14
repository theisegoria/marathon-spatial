import CStudioBridge
import Foundation
import StudioKit

/// Sound to two-hand vibration, through the library's audio-to-haptics converter. Nothing here opens a device.
public enum HapticRender {
    public static func parameters(_ s: HapticFeelSettings) -> ms_audio_haptics_params {
        var p = ms_audio_haptics_params()
        let preset: ms_audio_haptics_preset = switch s.character {
        case .general: MS_AUDIO_HAPTICS_GENERAL
        case .weapon: MS_AUDIO_HAPTICS_WEAPON
        case .explosion: MS_AUDIO_HAPTICS_EXPLOSION
        case .impact: MS_AUDIO_HAPTICS_IMPACT
        case .footstep: MS_AUDIO_HAPTICS_FOOTSTEP
        case .ambience: MS_AUDIO_HAPTICS_AMBIENCE
        case .music: MS_AUDIO_HAPTICS_MUSIC
        case .voice: MS_AUDIO_HAPTICS_VOICE
        }
        _ = ms_audio_haptics_params_preset(preset, &p)
        p.body_gain *= Float(s.lowEnd)
        p.band_gain.0 *= Float(s.buzz); p.band_gain.1 *= Float(s.buzz); p.band_gain.2 *= Float(s.buzz)
        p.transient_gain *= Float(s.hits)
        p.width = Float(s.spread)
        p.drive = Float(s.strength)
        return p
    }

    /// Converts interleaved stereo.
    public static func convert(stereo: [Float], sampleRate: Double, settings: HapticFeelSettings) throws -> HapticTake {
        var p = parameters(settings)
        var converter: OpaquePointer?
        try check(ms_audio_haptics_create(Float(sampleRate), &p, &converter), "Starting the haptics converter")
        defer { ms_audio_haptics_destroy(converter) }
        let frames = stereo.count / 2
        var left = [Float](repeating: 0, count: frames), right = [Float](repeating: 0, count: frames)
        try check(ms_audio_haptics_process(converter, stereo, 2, UInt32(frames), &left, &right), "Converting sound to haptics")
        var meter = ms_audio_haptics_meter()
        ms_audio_haptics_get_meter(converter, &meter)
        let sound = (0..<frames).map { 0.5 * (stereo[2 * $0] + stereo[2 * $0 + 1]) }
        return HapticTake(sampleRate: sampleRate, sound: sound, left: left, right: right, onsets: Int(meter.onsets))
    }

    /// What a controller's small speaker would play of a mono sound: the controller virtual-bass preset (harmonics of the band it
    /// cannot play), then a 180 Hz second-order high-pass, as the game's speaker conditioning does.
    public static func controllerSpeaker(_ mono: [Float], sampleRate: Double) throws -> [Float] {
        var p = ms_virtual_bass_params()
        _ = ms_virtual_bass_params_preset(MS_VIRTUAL_BASS_CONTROLLER, &p)
        p.amount = 0.8
        var bass: OpaquePointer?
        try check(ms_virtual_bass_create(Float(sampleRate), &p, &bass), "Starting virtual bass")
        defer { ms_virtual_bass_destroy(bass) }
        var out = mono
        out.withUnsafeMutableBufferPointer { _ = ms_virtual_bass_process(bass, $0.baseAddress, nil, UInt32($0.count)) }
        let w = 2 * Double.pi * 180 / sampleRate, c = cos(w), alpha = sin(w) / 2.0.squareRoot(), a0 = 1 + alpha
        let b0 = (1 + c) / 2 / a0, b1 = -(1 + c) / a0, a1 = -2 * c / a0, a2 = (1 - alpha) / a0
        var z1 = 0.0, z2 = 0.0
        for i in out.indices {
            let x = Double(out[i]), y = b0 * x + z1
            z1 = b1 * x - a1 * y + z2
            z2 = b0 * x - a2 * y
            out[i] = Float(y)
        }
        return out
    }

    /// The library's bass handoff (ms_haptic_bass_handoff) for a project's output: headphones, two speakers (the virtual bass cut-off,
    /// a calibration's measured reach, or the assumed one) or speakers with a subwoofer.
    public static func bassSplit(_ h: BassHandoff, render: RenderSettings) throws -> HapticBandSplit {
        var out = ms_haptic_output_desc()
        switch render.hapticOutputKind {
        case .headphones: out.kind = UInt32(MS_HAPTIC_OUTPUT_HEADPHONES.rawValue)
        case .stereoSpeakers: out.kind = UInt32(MS_HAPTIC_OUTPUT_STEREO_SPEAKERS.rawValue)
        case .speakersWithSubwoofer: out.kind = UInt32(MS_HAPTIC_OUTPUT_SPEAKERS_WITH_SUB.rawValue)
        }
        out.built_in = h.builtInSpeakers ? 1 : 0
        if let c = render.speakerCalibration, c.applies(to: render.output), let cutoff = c.lowCutoffHz { out.measured_cutoff_hz = Float(cutoff) }
        if (render.virtualBass ?? 0) > 0 { out.virtual_bass_cutoff_hz = Float(render.virtualBassCutoffHz ?? 160) }
        var p = ms_haptic_bass_params()
        ms_haptic_bass_params_default(&p)
        p.headphone_low_gain = Float(min(2, max(0, h.headphoneLowGain)))
        p.sub_low_gain = Float(min(1, max(0, h.subLowGain)))
        p.high_gain = Float(min(2, max(0, h.highGain)))
        var g = ms_haptic_band_gains()
        try check(ms_haptic_bass_handoff(&out, &p, &g), "Choosing the bass handoff")
        let source: HapticBandSplit.CutoffSource = switch g.cutoff_source {
        case UInt32(MS_HAPTIC_CUTOFF_ASSUMED.rawValue): .assumed
        case UInt32(MS_HAPTIC_CUTOFF_VIRTUAL_BASS.rawValue): .virtualBass
        case UInt32(MS_HAPTIC_CUTOFF_MEASURED.rawValue): .measured
        case UInt32(MS_HAPTIC_CUTOFF_SUBWOOFER.rawValue): .subwoofer
        default: .none
        }
        return HapticBandSplit(splitHz: Double(g.split_hz), lowGain: Double(g.low_gain), highGain: Double(g.high_gain),
                               speakerCutoffHz: Double(g.speaker_cutoff_hz), missingShare: Double(g.missing_share), cutoffSource: source)
    }

    /// The take with the handoff's two-band gains on both hands (ms_haptic_bands_process, a Linkwitz-Riley split at once, no ramp).
    public static func applyBassSplit(_ split: HapticBandSplit, to take: HapticTake) throws -> HapticTake {
        var g = ms_haptic_band_gains()
        g.split_hz = Float(split.splitHz)
        g.low_gain = Float(split.lowGain)
        g.high_gain = Float(split.highGain)
        var bands: OpaquePointer?
        try check(ms_haptic_bands_create(Float(take.sampleRate), &g, 0.05, &bands), "Starting the grips' band split")
        defer { ms_haptic_bands_destroy(bands) }
        try check(ms_haptic_bands_set_now(bands, &g), "Setting the grips' band split")
        let frames = min(take.left.count, take.right.count)
        var interleaved = [Float](repeating: 0, count: frames * 2)
        for i in 0..<frames { interleaved[2 * i] = take.left[i]; interleaved[2 * i + 1] = take.right[i] }
        try check(ms_haptic_bands_process(bands, &interleaved, UInt32(frames)), "Splitting the grips' bands")
        var out = take
        out.left = (0..<frames).map { interleaved[2 * $0] }
        out.right = (0..<frames).map { interleaved[2 * $0 + 1] }
        return out
    }

    /// Converts, then hands the bass off for the project's output when the handoff is on, then sets the level of the character's
    /// haptic mix bus when the project edits the mix. With neither, the take is the converter's own.
    public static func convert(stereo: [Float], sampleRate: Double, settings: HapticFeelSettings, render: RenderSettings) throws -> HapticTake {
        var take = try convert(stereo: stereo, sampleRate: sampleRate, settings: settings)
        if let handoff = settings.bassHandoff { take = try applyBassSplit(bassSplit(handoff, render: render), to: take) }
        return try GameHapticsRender.applyMix(settings, to: take)
    }

    /// An Equalizer APO / AutoEq parametric file through the library's parser; nil when it holds no filter.
    public static func parseEQ(_ text: String) -> ms_output_eq? {
        var eq = ms_output_eq()
        let status = text.withCString { ms_output_eq_parse($0, &eq) }
        return status == MS_OK || status == MS_ERR_LIMIT_REACHED ? eq : nil
    }

    /// How many filters a correction file holds, for display; 0 when it cannot be read.
    public static func eqFilterCount(_ text: String) -> Int { parseEQ(text).map { Int($0.count) } ?? 0 }

    /// Renders a request offline and returns its interleaved stereo, for converting as often as the settings change.
    public static func renderStereo(_ c: EngineConfiguration, _ r: RenderRequest) throws -> [Float] {
        var stereo: [Float] = []
        stereo.reserveCapacity(Int(r.durationSeconds * c.sampleRate) * 2)
        try OfflineRender.run(c, r) { stereo.append(contentsOf: $0.samples) }
        return stereo
    }
}
