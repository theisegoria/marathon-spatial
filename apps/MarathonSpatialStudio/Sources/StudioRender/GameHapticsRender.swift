import CStudioBridge
import Foundation
import StudioKit

/// The game host's haptics settings through the library: what each control means in the library's own terms, offline, with no
/// device opened. Simulation grips (marathon_spatial_contact_haptics.h), failure precursors (marathon_spatial_precursor.h), the
/// radio voice of the pad speaker (marathon_spatial_radio.h) and the haptic mix (marathon_spatial_haptic_mix.h).
public enum GameHapticsRender {
    // MARK: Simulation grips

    public static func contactConfig(_ s: SimulationGripSettings) -> ms_contact_haptics_config {
        var c = ms_contact_haptics_config()
        ms_contact_haptics_config_default(&c)
        c.weighting = Float(s.weighting)
        c.domain = s.driveDomain == .displacement ? MS_CONTACT_DRIVE_DISPLACEMENT : MS_CONTACT_DRIVE_ACCELERATION
        c.max_boost_db = Float(s.maxBoostDB)
        c.band_top_hz = Float(s.bandTopHz)
        c.full_scale = Float(s.fullScale)
        c.far_hand_floor = Float(s.farHandFloor)
        return c
    }

    /// One point of the grips' drive curve: the skin's detection threshold and the drive gain the settings give, both re 250 Hz.
    public struct GripCurvePoint: Sendable, Equatable {
        public var hz: Double
        public var thresholdDB: Double
        public var driveDB: Double
        /// Above the band top nothing is synthesised.
        public var inBand: Bool
    }

    /// The threshold and the drive gain from 10 Hz to 1 kHz, log spaced.
    public static func gripCurve(_ s: SimulationGripSettings, points: Int = 41) throws -> [GripCurvePoint] {
        var c = contactConfig(s)
        var h: OpaquePointer?
        try check(ms_contact_haptics_create(48000, &c, &h), "Starting the simulation grips")
        defer { ms_contact_haptics_destroy(h) }
        let n = max(2, points)
        return (0..<n).map { i in
            let hz = 10 * pow(100, Double(i) / Double(n - 1))
            let gain = Double(ms_contact_haptics_equal_felt_gain(h, Float(hz)))
            return GripCurvePoint(hz: hz, thresholdDB: Double(ms_contact_haptics_threshold_db(Float(hz))),
                                  driveDB: 20 * log10(max(gain, 1e-6)), inBand: hz <= s.bandTopHz)
        }
    }

    /// An impact on the generic row, as the game posts one: the transient, plus one body mode when bodyHz is above zero.
    /// Rendered offline at 48 kHz into both hands; the sound lane is silent.
    public static func gripImpact(_ s: SimulationGripSettings, impulseNs: Double, contactSeconds: Double, bodyHz: Double,
                                  pan: Double = 0, seconds: Double = 0.4) throws -> HapticTake {
        let rate = 48000.0
        var c = contactConfig(s)
        var h: OpaquePointer?
        try check(ms_contact_haptics_create(Float(rate), &c, &h), "Starting the simulation grips")
        defer { ms_contact_haptics_destroy(h) }
        var taken = MS_CONTACT_EXACT
        let row = ms_contact_haptics_resolve(h, "generic", "generic", &taken)
        var impact = ms_contact_impact()
        impact.row = row
        impact.impulse_ns = Float(max(0, impulseNs))
        impact.contact_seconds = Float(max(0, contactSeconds))
        impact.pan = Float(min(1, max(-1, pan)))
        impact.gain = 1
        if bodyHz > 0 {
            impact.mode_count = 1
            impact.mode_hz.0 = Float(bodyHz)
            impact.mode_amplitude.0 = 1
            impact.mode_decay_seconds.0 = 0.06
        }
        try check(ms_contact_haptics_impact(h, &impact), "Posting the impact")
        let frames = Int(seconds * rate)
        var left = [Float](repeating: 0, count: frames), right = [Float](repeating: 0, count: frames)
        try check(ms_contact_haptics_render(h, UInt32(frames), &left, &right), "Rendering the grips")
        return HapticTake(sampleRate: rate, sound: [Float](repeating: 0, count: frames), left: left, right: right, onsets: 1)
    }

    // MARK: Failure precursors

    public struct ResolvedVoice: Sendable, Equatable {
        public var weight, onset, maxRateHz, slipShare, yieldShare, durationSeconds: Double
        public var synthesised: Bool
    }

    /// Every value the precursor model will use: the material's defaults with the project's edits applied.
    public struct ResolvedPrecursor: Sendable, Equatable {
        public var holdShare, felicity, memberFrequencyHz, bodyFrequencyHz, audioGain, hapticGain: Double
        public var voices: [ResolvedVoice]
    }

    public static func precursorParams(_ s: PrecursorSettings) throws -> ms_precursor_params {
        var p = ms_precursor_params()
        try check(ms_precursor_params_default(ms_precursor_material(rawValue: UInt32(s.material.rawValue)), &p), "Reading the material's defaults")
        if let v = s.holdShare { p.hold_share = Float(v) }
        if let v = s.felicity { p.felicity = Float(v) }
        if let v = s.memberFrequencyHz { p.member_frequency_hz = Float(v) }
        if let v = s.bodyFrequencyHz { p.body_frequency_hz = Float(v) }
        if let v = s.audioGain { p.audio_gain = Float(v) }
        if let v = s.hapticGain { p.haptic_gain = Float(v) }
        withVoices(&p) { rules in
            for voice in PrecursorVoice.allCases {
                let o = s.voice(voice)
                let i = voice.rawValue
                if let v = o.weight { rules[i].weight = Float(v) }
                if let v = o.onset { rules[i].onset = Float(v) }
                if let v = o.maxRateHz { rules[i].max_rate_hz = Float(v) }
                if let v = o.slipShare { rules[i].slip_share = Float(v) }
                if let v = o.yieldShare { rules[i].yield_share = Float(v) }
                if let v = o.durationSeconds { rules[i].duration_s = Float(v) }
            }
        }
        for voice in PrecursorVoice.allCases {
            guard let on = s.voice(voice).synthesised else { continue }
            let bit = UInt32(1) << UInt32(voice.rawValue)
            p.audio_synth_mask = on ? p.audio_synth_mask | bit : p.audio_synth_mask & ~bit
        }
        return p
    }

    public static func resolve(_ s: PrecursorSettings) throws -> ResolvedPrecursor {
        var p = try precursorParams(s)
        var voices: [ResolvedVoice] = []
        let mask = p.audio_synth_mask
        withVoices(&p) { rules in
            voices = PrecursorVoice.allCases.map { v in
                let r = rules[v.rawValue]
                return ResolvedVoice(weight: Double(r.weight), onset: Double(r.onset), maxRateHz: Double(r.max_rate_hz),
                                     slipShare: Double(r.slip_share), yieldShare: Double(r.yield_share),
                                     durationSeconds: Double(r.duration_s), synthesised: mask & (1 << UInt32(v.rawValue)) != 0)
            }
        }
        return ResolvedPrecursor(holdShare: Double(p.hold_share), felicity: Double(p.felicity),
                                 memberFrequencyHz: Double(p.member_frequency_hz), bodyFrequencyHz: Double(p.body_frequency_hz),
                                 audioGain: Double(p.audio_gain), hapticGain: Double(p.haptic_gain), voices: voices)
    }

    /// The material's own values, for each control's reset.
    public static func defaults(_ material: PrecursorMaterial) throws -> ResolvedPrecursor {
        var s = PrecursorSettings()
        s.material = material
        return try resolve(s)
    }

    /// What the preview load produces (ms_precursor_expect): each voice's rate and intensity, the groan's pitch and the urgency.
    public struct Expectation: Sendable, Equatable {
        public var rateHz: [Double]
        public var intensity: [Double]
        public var groanHz: Double
        public var urgency: Double
    }

    public static func expect(_ s: PrecursorSettings, utilisation: Double? = nil) throws -> Expectation {
        var p = try precursorParams(s)
        let load = s.preview
        var d = ms_precursor_drive()
        d.utilisation = Float(utilisation ?? load.utilisation)
        d.utilisation_rate_per_s = Float(load.risePerSecond)
        d.yielded_fraction = Float(load.yielded)
        d.yield_rate_per_s = 0
        d.slip_speed_m_s = Float(load.slipMetresPerSecond)
        d.compression = load.compression ? 1 : 0
        var e = ms_precursor_expectation()
        try check(ms_precursor_expect(&p, &d, &e), "Predicting the warning")
        let count = PrecursorVoice.allCases.count
        let rates = withUnsafeBytes(of: e.rate_hz) { Array($0.bindMemory(to: Float.self).prefix(count)) }
        let levels = withUnsafeBytes(of: e.intensity) { Array($0.bindMemory(to: Float.self).prefix(count)) }
        return Expectation(rateHz: rates.map(Double.init), intensity: levels.map(Double.init), groanHz: Double(e.groan_hz),
                           urgency: Double(e.urgency))
    }

    /// Urgency across utilisation 0 to 1.2 at the preview's other values, for a curve.
    public static func urgencyCurve(_ s: PrecursorSettings, points: Int = 49) throws -> [(utilisation: Double, urgency: Double)] {
        let n = max(2, points)
        return try (0..<n).map { i in
            let u = 1.2 * Double(i) / Double(n - 1)
            return (u, try expect(s, utilisation: u).urgency)
        }
    }

    private static func withVoices(_ p: inout ms_precursor_params, _ body: (UnsafeMutablePointer<ms_precursor_voice_rule>) -> Void) {
        withUnsafeMutablePointer(to: &p.voice) { tuple in
            tuple.withMemoryRebound(to: ms_precursor_voice_rule.self, capacity: Int(MS_PRECURSOR_WARNING_VOICES)) { body($0) }
        }
    }

    // MARK: Pad speaker radio voice

    public static func radioParams(_ r: RadioVoiceSettings) -> ms_radio_params {
        var p = ms_radio_params()
        ms_radio_params_default(&p)
        p.low_hz = Float(r.lowHz)
        p.high_hz = Float(r.highHz)
        p.drive = Float(r.drive)
        p.distortion = Float(r.distortion)
        p.hiss_db = Float(r.hissDB)
        p.squelch_db = Float(r.squelchDB)
        p.squelch_open_ms = Float(r.squelchOpenMs)
        p.squelch_close_ms = Float(r.squelchCloseMs)
        p.output_gain = Float(r.outputGain)
        p.seed = r.seed
        return p
    }

    /// The radio band's magnitude response, dB, at log-spaced frequencies from 50 Hz to 16 kHz.
    public static func radioResponse(_ r: RadioVoiceSettings, points: Int = 49) throws -> [(hz: Double, db: Double)] {
        var p = radioParams(r)
        var radio: OpaquePointer?
        try check(ms_radio_create(48000, &p, &radio), "Starting the radio voice")
        defer { ms_radio_destroy(radio) }
        let n = max(2, points)
        return (0..<n).map { i in
            let hz = 50 * pow(320, Double(i) / Double(n - 1))
            return (hz, Double(ms_radio_response_db(radio, Float(hz))))
        }
    }

    /// A mono clip voiced as a radio line, keyed open for its length (ms_radio_voice_clip): the same length out as in.
    public static func radioVoice(_ mono: [Float], sampleRate: Double, _ r: RadioVoiceSettings) throws -> [Float] {
        var p = radioParams(r)
        var out = [Float](repeating: 0, count: mono.count)
        try check(ms_radio_voice_clip(Float(sampleRate), &p, mono, UInt32(mono.count), &out), "Voicing the radio line")
        return out
    }

    // MARK: Haptic mix

    /// The default graph with the project's bus edits and priority duck.
    public static func mixGraph(_ m: HapticMixSettings) -> ms_haptic_mix_graph {
        var g = ms_haptic_mix_graph()
        ms_haptic_mix_graph_default(&g)
        withUnsafeMutablePointer(to: &g.buses) { tuple in
            tuple.withMemoryRebound(to: ms_haptic_bus_desc.self, capacity: Int(MS_HAPTIC_MIX_MAX_BUSES)) { buses in
                for bus in HapticBus.allCases where bus.rawValue < Int(g.bus_count) {
                    buses[bus.rawValue].volume_db = m.isMuted(bus) ? -96 : Float(max(-96, m.volumeDB(bus)))
                    buses[bus.rawValue].muted = m.isMuted(bus) ? 1 : 0
                    buses[bus.rawValue].priority = UInt32(m.priority(bus))
                }
            }
        }
        g.priority_duck_db = Float(m.priorityDuckDB)
        g.priority_threshold_db = Float(m.priorityThresholdDB)
        return g
    }

    /// Each bus's linear gain with nothing playing (no duck engaged), from the library's mix state.
    public static func restingGains(_ m: HapticMixSettings) throws -> [HapticBus: Double] {
        var g = mixGraph(m)
        try check(ms_haptic_mix_graph_validate(&g), "Checking the haptic mix")
        var mix: OpaquePointer?
        try check(ms_haptic_mix_create(&g, &mix), "Starting the haptic mix")
        defer { ms_haptic_mix_destroy(mix) }
        var state = ms_haptic_mix_state()
        try check(ms_haptic_mix_update(mix, 0.02, &state), "Updating the haptic mix")
        let gains = withUnsafeBytes(of: state.bus_gain) { Array($0.bindMemory(to: Float.self)) }
        return Dictionary(uniqueKeysWithValues: HapticBus.allCases.map { ($0, Double(gains[$0.rawValue])) })
    }

    /// The deepest duck each bus takes while `source` plays loud (0 dB), after `seconds` of it: what the duck rules and the
    /// priority duck do together.
    public static func duckWhilePlaying(_ m: HapticMixSettings, source: HapticBus, seconds: Double = 0.5) throws -> [HapticBus: Double] {
        var g = mixGraph(m)
        var mix: OpaquePointer?
        try check(ms_haptic_mix_create(&g, &mix), "Starting the haptic mix")
        defer { ms_haptic_mix_destroy(mix) }
        for bus in HapticBus.allCases {
            _ = ms_haptic_mix_set_bus_activity(mix, UInt32(bus.rawValue), bus == source ? 0 : MS_HAPTIC_MIX_SILENT_DB)
        }
        var state = ms_haptic_mix_state()
        let steps = max(1, Int(seconds / 0.01))
        for _ in 0..<steps { try check(ms_haptic_mix_update(mix, 0.01, &state), "Updating the haptic mix") }
        let ducks = withUnsafeBytes(of: state.duck_db) { Array($0.bindMemory(to: Float.self)) }
        return Dictionary(uniqueKeysWithValues: HapticBus.allCases.map { ($0, Double(ducks[$0.rawValue])) })
    }

    /// A take at its character's bus level, as the game's mix would hand it to the grips at rest.
    public static func applyMix(_ settings: HapticFeelSettings, to take: HapticTake) throws -> HapticTake {
        guard let mix = settings.hapticMix, let bus = settings.character.bus else { return take }
        let gain = Float(try restingGains(mix)[bus] ?? 1)
        guard gain != 1 else { return take }
        var out = take
        out.left = take.left.map { $0 * gain }
        out.right = take.right.map { $0 * gain }
        return out
    }

    private static func check(_ status: ms_status, _ what: String) throws {
        guard status == MS_OK else { throw GameHapticsError(what: what, status: Int(status.rawValue)) }
    }
}

public struct GameHapticsError: Error, LocalizedError, Sendable {
    public var what: String
    public var status: Int
    public var errorDescription: String? { "\(what) failed (library status \(status))." }
}
