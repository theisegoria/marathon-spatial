import Foundation

/// Which output the listener hears in an A/B comparison. Window state, not part of the document.
public enum ListeningSide: String, Codable, Hashable, Sendable, CaseIterable, Identifiable {
    /// Everything the document asks for: HRTF or the canceller, headphone EQ, quiet listening, dynamics, the virtualizer.
    case processed
    /// The same scene as a plain stereo pan with every output stage off, level-matched to the processed side.
    case reference
    public var id: String { rawValue }
    public var title: String { self == .processed ? "Processed" : "Reference" }
    public var letter: String { self == .processed ? "A" : "B" }
    public var other: ListeningSide { self == .processed ? .reference : .processed }
}

public extension RenderSettings {
    /// Apple's mixer needs its own engine, which cannot change mid-play, so AirPods output has no reference to switch to.
    var supportsReference: Bool { !output.usesAppleSpatial }

    /// The reference side: the scene panned to plain stereo, with no HRTF, canceller, headphone EQ, room floor, virtual bass,
    /// virtualizer, quiet listening, dynamics or loudness normalisation. `matchGainDB` is added to the master volume to level-match
    /// it. The limiter keeps the document's setting: it only acts above full scale, and changing it would rebuild the engine.
    func referenceStereo(matchGainDB: Double = 0) -> RenderSettings {
        var r = self
        r.output = .stereo
        r.headphoneEQ = nil
        r.roomFloorDB = nil
        r.listeningRoom = nil
        r.virtualBass = nil
        r.outputProcessing = nil
        // Speaker correction belongs to the speakers, so a speaker reference keeps it; a headphone one must not gain it.
        if output != .stereo && output != .speakers3D { r.speakerCalibration = nil }
        r.masterGainDB = masterGainDB + matchGainDB
        return r
    }
}

/// Level matching for the A/B comparison, so the louder side does not win by being louder.
public enum LevelMatch {
    /// Never more than this either way: a bigger gap means one side is near silence and the reading is not to be trusted.
    public static let maximumGainDB = 18.0
    /// Below this the meter is reading silence.
    public static let silenceLUFS = -70.0

    /// The gain to add to the reference so it is as loud as the processed side, dB. 0 when either reading is missing or silent.
    public static func referenceGainDB(processedLUFS: Double?, referenceLUFS: Double?) -> Double {
        guard let p = processedLUFS, let r = referenceLUFS, p.isFinite, r.isFinite, p > silenceLUFS, r > silenceLUFS else { return 0 }
        return min(maximumGainDB, max(-maximumGainDB, p - r))
    }
}

/// Switching sides without a click: the output dips to silence along a raised-cosine curve, the engine swaps settings while
/// silent, then the output rises again. The engine plays one configuration at a time, so the two sides cannot overlap; each
/// half is short enough (24 ms by default) to hear as a switch, not a gap.
public struct ABCrossfade: Sendable, Equatable {
    public enum Phase: Sendable, Equatable {
        case idle
        case fadingOut(elapsed: Double)
        /// Silent: the engine is taking the other side's settings. Nothing moves until `swapFinished()`.
        case swapping
        case fadingIn(elapsed: Double)
    }

    public var fadeSeconds: Double
    public private(set) var phase: Phase = .idle
    /// The side heard now: it changes at the swap, while the output is silent.
    public private(set) var live: ListeningSide
    /// The side asked for last.
    public private(set) var target: ListeningSide

    public init(side: ListeningSide = .processed, fadeSeconds: Double = 0.024) {
        live = side
        target = side
        self.fadeSeconds = max(0.001, fadeSeconds)
    }

    public var isSwitching: Bool { phase != .idle }

    /// The output gain to apply now, 0 to 1.
    public var trim: Double {
        switch phase {
        case .idle: 1
        case .swapping: 0
        case .fadingOut(let t): Self.curve(1 - min(1, t / fadeSeconds))
        case .fadingIn(let t): Self.curve(min(1, t / fadeSeconds))
        }
    }

    /// Raised cosine: no corner at either end, so no click.
    static func curve(_ x: Double) -> Double { 0.5 - 0.5 * cos(.pi * max(0, min(1, x))) }

    /// Ask for a side. Returns true when a fade begins. Asking again mid-switch retargets: a fade-in in progress turns round.
    @discardableResult
    public mutating func request(_ side: ListeningSide) -> Bool {
        target = side
        switch phase {
        case .idle:
            guard side != live else { return false }
            phase = .fadingOut(elapsed: 0)
            return true
        case .fadingIn(let t):
            guard side != live else { return false }
            // Turn round from the same level: fade out from where the fade-in had got to.
            phase = .fadingOut(elapsed: fadeSeconds * (1 - min(1, t / fadeSeconds)))
            return true
        case .fadingOut, .swapping:
            return false
        }
    }

    public mutating func toggle() { request(target.other) }

    /// Moves time on. Returns true exactly when the fade-out has finished and the engine should take `target`'s settings.
    public mutating func advance(by seconds: Double) -> Bool {
        switch phase {
        case .idle, .swapping:
            return false
        case .fadingOut(let t):
            let next = t + max(0, seconds)
            if next >= fadeSeconds {
                phase = .swapping
                return true
            }
            phase = .fadingOut(elapsed: next)
            return false
        case .fadingIn(let t):
            let next = t + max(0, seconds)
            phase = next >= fadeSeconds ? .idle : .fadingIn(elapsed: next)
            return false
        }
    }

    /// The engine has the target's settings: the target is live and the output rises again. If the target moved while swapping,
    /// the caller sees `needsAnotherSwap` and swaps again before calling this.
    public mutating func swapFinished(to side: ListeningSide) {
        guard phase == .swapping else { return }
        live = side
        phase = .fadingIn(elapsed: 0)
    }

    /// The target changed while the engine was swapping.
    public var needsAnotherSwap: Bool { phase == .swapping && live != target }

    /// Jumps to a side with no fade, when nothing is playing.
    public mutating func set(_ side: ListeningSide) {
        live = side
        target = side
        phase = .idle
    }
}

/// Where the inspector can be scrolled to.
public enum InspectorAnchor: String, Hashable, Sendable {
    case render, output
}

/// One stage of the output chain as the chain strip draws it.
public struct ChainStage: Hashable, Sendable, Identifiable {
    public enum Kind: String, Hashable, Sendable, CaseIterable {
        case sources, spatial, virtualizer, roomFloor, headphoneEQ, virtualBass, crossover, speakerCorrection, quietListening, dynamics, limiter, device
    }
    public var kind: Kind
    public var title: String
    public var symbol: String
    public var isOn: Bool
    /// What the stage does, in plain words, and whether it is on.
    public var explanation: String
    public var anchor: InspectorAnchor
    public var id: Kind { kind }
}

/// The active output chain, in the order the engine runs it, for the stages that apply to the current output.
public enum SignalChain {
    public static func stages(for render: RenderSettings, sourceCount: Int, stereoBedCount: Int = 0) -> [ChainStage] {
        let o = render.processing
        let output = render.output
        var out: [ChainStage] = []
        out.append(ChainStage(kind: .sources, title: "Sources", symbol: "speaker.wave.2", isOn: sourceCount > 0,
                              explanation: sourceCount == 0 ? "Nothing in the scene makes sound yet."
                                  : "\(sourceCount) sound\(sourceCount == 1 ? "" : "s") in the room, with their distance, reflections and reverb.",
                              anchor: .render))
        let spatial: (String, String, String) = switch output {
        case .binaural: ("HRTF", "ear", "Shapes each sound the way your head and ears would, so it seems to come from its place around you.")
        case .speakers3D: ("HRTF + Canceller", "hifispeaker.2", "Renders for two ears, then cancels each speaker's sound at the far ear so the 3D image survives on speakers.")
        case .stereo: ("Stereo pan", "slider.horizontal.below.rectangle", "Places each sound between the two speakers by level. No 3D processing.")
        case .appleSpatial: ("Apple Spatial", "airpodspro", "Renders a 7.1.4 bed that Apple's mixer turns into sound for AirPods, with its own head tracking.")
        }
        out.append(ChainStage(kind: .spatial, title: spatial.0, symbol: spatial.1, isOn: true, explanation: spatial.2, anchor: .render))
        if output == .binaural {
            let on = o.virtualizer
            out.append(ChainStage(kind: .virtualizer, title: "Virtualizer", symbol: "hifispeaker.and.homepod", isOn: on,
                                  explanation: "Plays stereo beds as two speakers in front of you instead of inside your head. "
                                      + (on ? (stereoBedCount == 0 ? "On, but there is no stereo bed to act on." : "On.") : "Off."),
                                  anchor: .output))
        }
        if output == .binaural || output == .appleSpatial {
            let on = (render.roomFloorDB ?? -40) > -40
            out.append(ChainStage(kind: .roomFloor, title: "Room floor", symbol: "sofa", isOn: on,
                                  explanation: "A quiet living-room tail under everything that brings dry sounds out of your head. "
                                      + (on ? (render.matchedRoom.map { "On, matched to your room: \($0.title)." } ?? "On.") : "Off."),
                                  anchor: .render))
        }
        if output == .binaural {
            let on = render.headphoneEQ?.enabled ?? false
            out.append(ChainStage(kind: .headphoneEQ, title: "Headphone EQ", symbol: "headphones", isOn: on,
                                  explanation: "Corrects your headphones' own tone so they sound neutral. " + (on ? "On." : "Off."),
                                  anchor: .render))
        }
        if output == .stereo || output == .speakers3D {
            let on = (render.virtualBass ?? 0) > 0
            out.append(ChainStage(kind: .virtualBass, title: "Virtual bass", symbol: "waveform.path", isOn: on,
                                  explanation: "Plays bass the speakers cannot reach as its harmonics, which the ear hears as the low note. " + (on ? "On." : "Off."),
                                  anchor: .render))
            if render.speakerProfile == .discreteSub {
                out.append(ChainStage(kind: .crossover, title: "80 Hz crossover", symbol: "waveform", isOn: true,
                                      explanation: "Splits bass to a dedicated subwoofer channel when available. Stereo outputs stay full range.",
                                      anchor: .output))
            }
        }
        if output == .stereo || output == .speakers3D {
            let on = render.speakerCalibration?.applies(to: output) ?? false
            out.append(ChainStage(kind: .speakerCorrection, title: "Speaker EQ", symbol: "waveform.badge.mic", isOn: on,
                                  explanation: "Corrects your own speakers' level, timing and tone, as measured where you sit. "
                                      + (on ? "On." : render.speakerCalibration == nil ? "Not measured yet." : "Off."),
                                  anchor: .output))
        }
        out.append(ChainStage(kind: .quietListening, title: "Quiet listening", symbol: "ear.and.waveform", isOn: o.quietListening,
                              explanation: "Puts back the bass and treble the ear stops hearing as the master volume goes down. "
                                  + (o.quietListening ? (render.masterGainDB >= -0.5 ? "On, with nothing to do at 0 dB." : "On.") : "Off."),
                              anchor: .output))
        let dynamicsOn = o.dynamics != .off || o.loudnessTargetLUFS != nil
        out.append(ChainStage(kind: .dynamics, title: "Dynamics", symbol: "dial.medium", isOn: dynamicsOn,
                              explanation: "Compression and loudness normalisation on the finished mix. "
                                  + (dynamicsOn ? "\(o.dynamics.title)\(o.loudnessTargetLUFS.map { String(format: ", toward %.0f LUFS", $0) } ?? "")." : "Off."),
                              anchor: .output))
        out.append(ChainStage(kind: .limiter, title: "Limiter", symbol: "light.beacon.max", isOn: render.limiter,
                              explanation: "Stops the output from going over full scale, so nothing clips. " + (render.limiter ? "On." : "Off."),
                              anchor: .render))
        let device: (String, String) = switch output {
        case .binaural: ("Headphones", "headphones")
        case .stereo, .speakers3D: ("Speakers", "hifispeaker.2.fill")
        case .appleSpatial: ("AirPods", "airpodspro")
        }
        out.append(ChainStage(kind: .device, title: device.0, symbol: device.1, isOn: true,
                              explanation: "The output device: \(output.title).", anchor: .render))
        return out
    }
}
