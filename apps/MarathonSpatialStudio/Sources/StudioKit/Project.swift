import Foundation

/// Identifies a material in `SpatialProject.materials`.
public typealias MaterialID = String

/// Frequency-dependent acoustic data, passed to the library as plain data.
public struct AcousticMaterial: Codable, Hashable, Sendable, Identifiable {
    /// Octave band centres of `absorption`, in Hz.
    public static let bandsHz: [Double] = [62.5, 125, 250, 500, 1000, 2000, 4000, 8000]

    public var id: MaterialID
    public var name: String
    public var absorption: [Double]
    public var scattering: Double
    /// Energy through one crossing of the surface, in dB; the library takes it as a linear energy fraction per band.
    public var transmissionDB: Double
    /// Palette index, so that the swatch colour lives in the UI and the file stays plain data.
    public var swatch: Int

    public init(id: MaterialID, name: String, absorption: [Double], scattering: Double, transmissionDB: Double, swatch: Int) {
        self.id = id; self.name = name; self.absorption = absorption
        self.scattering = scattering; self.transmissionDB = transmissionDB; self.swatch = swatch
    }

    /// Mean of the mid bands (500 Hz to 2 kHz), for captions and quick comparison.
    public var midAbsorption: Double { (absorption[3] + absorption[4] + absorption[5]) / 3 }
}

public struct Block: Codable, Hashable, Sendable, Identifiable {
    public var id = UUID()
    public var name: String
    public var center: Vec3
    public var size: Vec3
    public var material: MaterialID
    public init(name: String, center: Vec3, size: Vec3, material: MaterialID) {
        self.name = name; self.center = center; self.size = size; self.material = material
    }
}

/// An extruded polygon room: `outline` in plan, floor at y = 0, ceiling at y = height.
public struct Room: Codable, Hashable, Sendable {
    public var outline: [Vec2]
    public var height: Double
    /// One material per outline edge; edge i runs from outline[i] to outline[i + 1].
    public var walls: [MaterialID]
    public var floor: MaterialID
    public var ceiling: MaterialID
    public var blocks: [Block]

    public init(outline: [Vec2], height: Double, walls: [MaterialID], floor: MaterialID, ceiling: MaterialID, blocks: [Block] = []) {
        self.outline = outline; self.height = height; self.walls = walls
        self.floor = floor; self.ceiling = ceiling; self.blocks = blocks
    }

    public static func shoebox(width: Double, depth: Double, height: Double, walls: MaterialID, floor: MaterialID, ceiling: MaterialID) -> Room {
        let w = width / 2, d = depth / 2
        return Room(outline: [Vec2(-w, -d), Vec2(w, -d), Vec2(w, d), Vec2(-w, d)], height: height,
                    walls: Array(repeating: walls, count: 4), floor: floor, ceiling: ceiling)
    }

    public var centroid: Vec2 {
        guard !outline.isEmpty else { return Vec2(0, 0) }
        var s = Vec2(0, 0)
        for p in outline { s = s + p }
        return s * (1 / Double(outline.count))
    }

    public func contains(_ p: Vec3) -> Bool {
        p.y >= 0 && p.y <= height && Polygon2.contains(outline, p.plan)
    }

    /// Split edge `index` at `point`; both halves keep the material. Returns the new vertex index.
    @discardableResult public mutating func splitWall(_ index: Int, at point: Vec2) -> Int {
        outline.insert(point, at: index + 1)
        walls.insert(walls[index], at: index + 1)
        return index + 1
    }

    /// Remove a vertex, merging its two walls, if the room stays a simple polygon.
    @discardableResult public mutating func removeVertex(_ index: Int) -> Bool {
        guard outline.count > 3, outline.indices.contains(index) else { return false }
        var next = outline
        next.remove(at: index)
        guard Polygon2.isSimple(next) else { return false }
        outline = next
        walls.remove(at: index)
        return true
    }
}

public struct Directivity: Codable, Hashable, Sendable {
    /// 0 is omnidirectional, 0.5 cardioid, 1 figure of eight.
    public var dipoleWeight: Double = 0
    /// Sharpens the pattern; 1 is the plain pattern.
    public var power: Double = 1
    public var yawDegrees: Double = 0
    public var pitchDegrees: Double = 0
    public init() {}

    /// Linear gain toward a direction given in degrees off the source's axis.
    public func gain(offAxisDegrees a: Double) -> Double {
        let c = cos(a * .pi / 180)
        return pow(abs((1 - dipoleWeight) + dipoleWeight * c), max(power, 0.01))
    }
}

/// Scripted movement, evaluated identically for live playback and offline export.
public enum Motion: Codable, Hashable, Sendable {
    case still
    case orbit(center: Vec2, radius: Double, periodSeconds: Double)
    /// Moves to `offset` and back, once per period.
    case shuttle(offset: Vec3, periodSeconds: Double)

    /// Position at `time` for an object at rest at `home`.
    public func position(home: Vec3, time: Double) -> Vec3 {
        switch self {
        case .still: return home
        case let .orbit(center, radius, period):
            guard period != 0 else { return home }
            let a = 2 * Double.pi * time / period
            return Vec3(center.x + radius * cos(a), home.y, center.z + radius * sin(a))
        case let .shuttle(offset, period):
            guard period != 0 else { return home }
            return home + offset * (0.5 - 0.5 * cos(2 * Double.pi * time / period))
        }
    }
}

/// Procedural signals, generated locally, so a project needs no imported audio to be auditioned.
public enum TestSignal: String, Codable, Hashable, Sendable, CaseIterable, Identifiable {
    case pinkNoise, whiteNoise, noiseBursts, clickTrain, sineSweep, tone440
    public var id: String { rawValue }
    public var title: String {
        switch self {
        case .pinkNoise: "Pink noise"
        case .whiteNoise: "White noise"
        case .noiseBursts: "Noise bursts"
        case .clickTrain: "Click train"
        case .sineSweep: "Sine sweep"
        case .tone440: "Tone 440 Hz"
        }
    }
}

public enum SourceContent: Codable, Hashable, Sendable {
    case none
    case clip(UUID)
    case signal(TestSignal)
}

public struct SoundSource: Codable, Hashable, Sendable, Identifiable {
    public var id = UUID()
    public var name: String
    public var position: Vec3
    public var content: SourceContent = .none
    public var gainDB: Double = 0
    public var startSeconds: Double = 0
    public var loops = true
    public var muted = false
    public var solo = false
    public var directivity = Directivity()
    public var motion: Motion = .still
    public var doppler = true
    public var airAbsorption = true
    public var nearField = true
    public var reflections = true
    /// How wide the source sounds, 0 (a point) to 180 degrees at the listener: an engine, a waterfall, a crowd. Nil is a point;
    /// absent in documents from before it existed.
    public var widthDegrees: Double?
    public var width: Double {
        get { widthDegrees ?? 0 }
        set { widthDegrees = min(180, max(0, newValue)) }
    }

    public init(name: String, position: Vec3, content: SourceContent = .none) {
        self.name = name; self.position = position; self.content = content
    }
}

public struct Listener: Codable, Hashable, Sendable {
    public var position: Vec3
    /// Heading in degrees: 0 faces -Z, positive turns toward +X.
    public var yawDegrees: Double = 0
    public var pitchDegrees: Double = 0
    public var motion: Motion = .still

    public init(position: Vec3) { self.position = position }

    public var forward: Vec3 {
        let y = yawDegrees * .pi / 180, p = pitchDegrees * .pi / 180
        return Vec3(sin(y) * cos(p), sin(p), -cos(y) * cos(p))
    }

    public var up: Vec3 {
        let y = yawDegrees * .pi / 180, p = pitchDegrees * .pi / 180
        return Vec3(-sin(y) * sin(p), cos(p), cos(y) * sin(p))
    }
}

/// Elastic constants for modal synthesis: plain data for the library.
public struct PhysicalMaterial: Codable, Hashable, Sendable, Identifiable {
    /// A library preset name. The library fills in contact properties from it; these fields override the elastic ones.
    public var id: String
    public var name: String
    public var densityKgM3: Double
    public var youngsModulusPa: Double
    public var poissonRatio: Double
    /// Structural loss factor: eta = 2 * xi. Larger rings shorter.
    public var lossFactor: Double

    public init(id: String, name: String, densityKgM3: Double, youngsModulusPa: Double, poissonRatio: Double, lossFactor: Double) {
        self.id = id; self.name = name; self.densityKgM3 = densityKgM3; self.youngsModulusPa = youngsModulusPa
        self.poissonRatio = poissonRatio; self.lossFactor = lossFactor
    }
}

public struct SoundingBody: Codable, Hashable, Sendable, Identifiable {
    public var id = UUID()
    public var name: String
    public var material: String
    public var position: Vec3
    /// Longest, middle and thickness in metres, in that order.
    public var size: Vec3
    /// Above 0, the box is a thin-walled panel of this thickness.
    public var wallThicknessM: Double = 0
    public var gainDB: Double = 0

    public init(name: String, material: String, position: Vec3, size: Vec3, wallThicknessM: Double = 0) {
        self.name = name; self.material = material; self.position = position; self.size = size; self.wallThicknessM = wallThicknessM
    }

    /// What the library models this box as, by the rule of its proportions.
    public var modelName: String {
        let s = sortedSize
        if wallThicknessM > 0, wallThicknessM < s.z { return "Panel" }
        if s.z < 0.2 * s.y { return "Plate" }
        return s.y < 0.2 * s.x ? "Bar" : "Block"
    }

    /// Size with its axes sorted longest first, as the library requires.
    public var sortedSize: Vec3 {
        let v = [size.x, size.y, size.z].sorted(by: >)
        return Vec3(v[0], v[1], v[2])
    }

    public func massKg(density: Double) -> Double {
        let s = sortedSize
        return density * s.x * s.y * (wallThicknessM > 0 ? min(wallThicknessM, s.z) : s.z)
    }

    /// Local strike position in metres from u, v in 0...1 across the broad face.
    public func localPosition(u: Double, v: Double) -> Vec3 {
        let s = sortedSize
        return Vec3((u - 0.5) * s.x, (v - 0.5) * s.y, s.z / 2)
    }
}

/// One hit on a body. `u` and `v` are in 0...1 across its striking face.
public struct Strike: Codable, Hashable, Sendable, Identifiable {
    public static let contactRange = 1e-5...0.02

    public var id = UUID()
    public var body: UUID
    public var timeSeconds: Double
    public var u: Double
    public var v: Double
    public var impulseNs: Double
    /// Half-sine contact duration: short is a hard mallet and excites high modes, long is a soft one.
    public var contactSeconds: Double

    public init(body: UUID, timeSeconds: Double, u: Double, v: Double, impulseNs: Double, contactSeconds: Double) {
        self.body = body; self.timeSeconds = timeSeconds; self.u = u; self.v = v
        self.impulseNs = impulseNs; self.contactSeconds = contactSeconds
    }
}

/// Higher-order ambisonic background, decoded through the same HRTFs. The clip holds (order + 1)^2 ACN/SN3D channels.
public struct AmbisonicBed: Codable, Hashable, Sendable, Identifiable {
    public var id = UUID()
    public var name: String
    public var clip: UUID
    public var gainDB: Double = 0
    public var yawDegrees: Double = 0
    public var loops = true
    /// Fixed to the head rather than the world.
    public var headLocked = false

    public init(name: String, clip: UUID) { self.name = name; self.clip = clip }

    /// Two channels play as plain stereo, fixed to the head, as music and cinematics do in a game.
    public static func isStereo(channels: Int) -> Bool { channels == 2 }
    /// A clip a bed can play: a whole ambisonic order, or stereo.
    public static func canPlay(channels: Int) -> Bool { isStereo(channels: channels) || order(channels: channels) != nil }

    /// The order a channel count represents, when it is a whole one.
    public static func order(channels: Int) -> Int? {
        let root = Int(Double(channels).squareRoot().rounded())
        return root >= 2 && root * root == channels ? root - 1 : nil
    }
}

public struct ClipReference: Codable, Hashable, Sendable, Identifiable {
    public var id = UUID()
    public var name: String
    /// SHA-256 of the file bytes: its name in the document and in the clip cache.
    public var sha256: String
    public var fileExtension: String
    public var frames: Int64
    public var sampleRate: Double
    public var channels: Int

    public init(name: String, sha256: String, fileExtension: String, frames: Int64, sampleRate: Double, channels: Int) {
        self.name = name; self.sha256 = sha256; self.fileExtension = fileExtension
        self.frames = frames; self.sampleRate = sampleRate; self.channels = channels
    }

    public var durationSeconds: Double { sampleRate > 0 ? Double(frames) / sampleRate : 0 }
    public var storedName: String { fileExtension.isEmpty ? sha256 : "\(sha256).\(fileExtension)" }
}

public enum OutputMode: String, Codable, Hashable, Sendable, CaseIterable, Identifiable {
    case binaural, stereo, speakers3D, appleSpatial
    public var id: String { rawValue }
    public var title: String {
        switch self {
        case .binaural: "Binaural (headphones)"
        case .stereo: "Stereo (speakers)"
        case .speakers3D: "3D speakers (crosstalk cancellation)"
        case .appleSpatial: "AirPods (Apple Spatial Audio)"
        }
    }
    /// The binaural render reaches the listener: on headphones, or on two speakers through the crosstalk canceller.
    public var isBinaural: Bool { self == .binaural || self == .speakers3D }
    /// Apple's spatial mixer renders the binaural from a 7.1.4 bed of the scene, with its own HRTF and head tracking.
    public var usesAppleSpatial: Bool { self == .appleSpatial }
}

/// Binaural sound on two speakers: where the speakers are, and whether the canceller follows the listener's head with the camera.
public struct CrosstalkSettings: Codable, Hashable, Sendable {
    /// Each speaker's angle off centre as the listener sees it: a laptop about 10, monitor speakers about 15, desk speakers about 30.
    public var spanDegrees = 10.0
    /// From the listener's head to each speaker.
    public var distanceMetres = 0.5
    /// Steer the canceller after the listener's head with the front camera.
    public var headTracking = false
    /// Where the listener sits when the camera is off: metres to the right of the speakers' centre line, within 0.4.
    /// Absent in documents from before it existed, which take the centre.
    public var seatOffsetMetres: Double? = nil
    public init() {}
}

public enum SpeakerProfile: String, Codable, CaseIterable, Sendable {
    case builtIn, desk, externalSub, discreteSub
    public var title: String {
        switch self {
        case .builtIn: "Mac speakers"
        case .desk: "Desk stereo"
        case .externalSub: "Stereo with speaker sub out"
        case .discreteSub: "Discrete 2.1"
        }
    }
    public var assumption: String {
        switch self {
        case .builtIn: "Generic Mac preset. Each speaker sits 10° off centre at 0.5 m."
        case .desk: "Each speaker sits 30° off centre at 0.8 m."
        case .externalSub: "Your speakers handle the crossover. The Mac sends two channels."
        case .discreteSub: "80 Hz crossover on a detected sub channel. Two-channel devices stay full range."
        }
    }
}

public struct RenderSettings: Codable, Hashable, Sendable {
    public var output: OutputMode = .binaural
    /// Nil retains saved geometry and leaves bass management off.
    public var speakerProfile: SpeakerProfile?
    /// Optional DSP upgrades. An older project has none enabled.
    public var fineRoomTail: Bool?
    public var convolutionHRTF: Bool?
    /// Eight-band reflections, on shared voices too. On in a new project; a document saved without it (before it was the default,
    /// or with it switched off) keeps the three-band path.
    public var octaveReflections: Bool? = true
    public var fullBandAir: Bool?
    public mutating func selectSpeakerProfile(_ choice: SpeakerProfile) {
        speakerProfile = choice
        let preset: SpeakerPlacement = choice == .builtIn ? .laptop : .desk
        crosstalkSettings.spanDegrees = preset.spanDegrees
        crosstalkSettings.distanceMetres = preset.distanceMetres
        virtualBassCutoffHz = choice == .builtIn ? 160 : 90
    }
    /// nil selects the library's default set.
    public var hrtfSet: String?
    /// 1 to 3.
    public var reflectionOrder = 3
    public var earlyReflections = true
    public var lateReverb = true
    public var reverbTrimDB = 0.0
    public var masterGainDB = 0.0
    /// A master peak limiter at 0 dBFS. Off keeps levels linear for measurement.
    public var limiter = true
    /// For 3D speakers. Absent in documents from before it existed, which take the defaults.
    public var crosstalk: CrosstalkSettings?
    public var crosstalkSettings: CrosstalkSettings {
        get { crosstalk ?? CrosstalkSettings() }
        set { crosstalk = newValue }
    }
    /// On speakers: the bass they cannot play is also played as its harmonics, which the ear hears as the low note. 0 is off, up to 2.
    /// Absent in older documents, which take off.
    public var virtualBass: Double?
    /// The listener's head width, ear to ear, 0.12 to 0.18 m; the set's interaural delays are fitted to it. Nil keeps the set's own.
    public var headWidthMetres: Double?
    /// How hrtfSet was chosen, when a Find My HRTF test chose it. Absent in older documents and when the set was picked by hand.
    public var hrtfFit: HRTFFitRecord?
    /// Headphones: a quiet living-room tail under everything, in dB (-40 to 0), which brings dry sounds out of the head. Nil is off:
    /// a project's own room usually does that job.
    public var roomFloorDB: Double?
    /// Headphones: the room the floor matches (the listener's own). Nil is Default, the plain floor at `roomFloorDB`; absent in
    /// older documents.
    public var listeningRoom: ListeningRoom?
    /// Headphones: false turns off head-orientation prediction. Nil is on (the library's default); absent in older documents.
    public var headPrediction: Bool?
    /// Headphones: the listener's parametric correction (an Equalizer APO / AutoEq file's text) and the file's name. Nil is off.
    public var headphoneEQ: HeadphoneEQ?
    /// The cut-off below which the speakers are taken to be silent: a laptop about 160 Hz, small desk speakers about 90 Hz.
    public var virtualBassCutoffHz: Double?
    /// Output dynamics, quiet-listening compensation and the stereo virtualizer. Nil is all off, and nothing is written until one
    /// is changed; absent in older documents.
    public var outputProcessing: OutputProcessing?
    public var processing: OutputProcessing {
        get { outputProcessing ?? OutputProcessing() }
        set { outputProcessing = newValue }
    }
    /// Speakers and 3D Speakers: the measured correction of the listener's own pair (and subwoofer). Absent in older documents and
    /// until a calibration is applied.
    public var speakerCalibration: SpeakerCalibration?
    /// How the ambisonic mix (beds, reverb tails) is decoded to the ears, and its order. Absent in older documents: the library's own.
    public var advanced: AdvancedRenderSettings?
    public var advancedSettings: AdvancedRenderSettings {
        get { advanced ?? AdvancedRenderSettings() }
        set { advanced = newValue.isDefault ? nil : newValue }
    }
    public init() {}
}

/// The library's binaural decoders for the ambisonic mix. Direct sources are unaffected.
public enum BinauralDecoderChoice: Int, Codable, Hashable, Sendable, CaseIterable, Identifiable {
    case libraryDefault = 0, leastSquares = 1, magnitudeLeastSquares = 2, magnitudeLeastSquaresCovariance = 3
    public var id: Int { rawValue }
    public var title: String {
        switch self {
        case .libraryDefault: "Library default"
        case .leastSquares: "Least squares"
        case .magnitudeLeastSquares: "Magnitude least squares"
        case .magnitudeLeastSquaresCovariance: "MagLS with diffuse coherence"
        }
    }
    public var summary: String {
        switch self {
        case .libraryDefault: "The library's choice, magnitude least squares: beds stay directional."
        case .leastSquares: "A complex fit at every frequency: dull and inside the head at low orders. For comparison."
        case .magnitudeLeastSquares: "Exact below about 2 kHz, magnitude only above it, where timing matters less to the ear."
        case .magnitudeLeastSquaresCovariance: "As magnitude least squares, then a diffuse field gets the set's own spread between the ears."
        }
    }
}

/// Engine choices that change how it is built. Every field decodes when absent.
public struct AdvancedRenderSettings: Codable, Hashable, Sendable {
    public var decoder = BinauralDecoderChoice.libraryDefault
    /// The shared ambisonic mix's order, 1 to 7. Higher is sharper and costs more.
    public var ambisonicOrder = 3
    public init() {}

    private enum CodingKeys: String, CodingKey { case decoder, ambisonicOrder }

    public init(from decoder: any Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        let d = AdvancedRenderSettings()
        self.decoder = (try? c.decodeIfPresent(BinauralDecoderChoice.self, forKey: .decoder)) ?? d.decoder
        ambisonicOrder = min(7, max(1, try c.decodeIfPresent(Int.self, forKey: .ambisonicOrder) ?? d.ambisonicOrder))
    }

    public var isDefault: Bool { self == AdvancedRenderSettings() }
}

/// The engine's output dynamics, as a game's audio menu offers them.
public enum DynamicsPreset: String, Codable, Hashable, Sendable, CaseIterable, Identifiable {
    case off, cinematic, night, smallSpeakers
    public var id: String { rawValue }
    public var title: String {
        switch self {
        case .off: "Off"
        case .cinematic: "Cinematic"
        case .night: "Night"
        case .smallSpeakers: "Small speakers"
        }
    }
    public var summary: String {
        switch self {
        case .off: "The full dynamic range, untouched."
        case .cinematic: "Gentle compression: loud moments a little tamer, the mix a little denser."
        case .night: "Quiet passages up and loud ones down, for late play at low volume."
        case .smallSpeakers: "Dense and quick, for laptop and controller speakers."
        }
    }
}

/// What happens to the finished mix on its way out. Every field decodes when absent, so later additions keep documents opening.
public struct OutputProcessing: Codable, Hashable, Sendable {
    public var dynamics: DynamicsPreset = .off
    /// Loudness normalisation toward this short-term loudness, LUFS (-40 to -5). Nil is off.
    public var loudnessTargetLUFS: Double?
    /// Equal-loudness compensation: as the master volume goes down, the bass and treble the ear loses are restored.
    public var quietListening = false
    /// Headphones: plain stereo played as two speakers in front of the listener instead of inside the head.
    public var virtualizer = false
    /// Each virtual speaker's angle off centre, 10 to 45 degrees.
    public var virtualizerAngleDegrees = 30.0
    /// The virtual speakers' room, 0 (anechoic) to 1.
    public var virtualizerRoom = 0.25

    public init() {}

    private enum CodingKeys: String, CodingKey {
        case dynamics, loudnessTargetLUFS, quietListening, virtualizer, virtualizerAngleDegrees, virtualizerRoom
    }

    public init(from decoder: any Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        let d = OutputProcessing()
        dynamics = (try? c.decodeIfPresent(DynamicsPreset.self, forKey: .dynamics)) ?? d.dynamics
        loudnessTargetLUFS = try c.decodeIfPresent(Double.self, forKey: .loudnessTargetLUFS)
        quietListening = try c.decodeIfPresent(Bool.self, forKey: .quietListening) ?? d.quietListening
        virtualizer = try c.decodeIfPresent(Bool.self, forKey: .virtualizer) ?? d.virtualizer
        virtualizerAngleDegrees = try c.decodeIfPresent(Double.self, forKey: .virtualizerAngleDegrees) ?? d.virtualizerAngleDegrees
        virtualizerRoom = try c.decodeIfPresent(Double.self, forKey: .virtualizerRoom) ?? d.virtualizerRoom
    }

    /// Nothing on: the output is the engine's own.
    public var isNeutral: Bool { dynamics == .off && loudnessTargetLUFS == nil && !quietListening && !virtualizer }
}

public struct SpatialProject: Codable, Hashable, Sendable {
    public static let formatVersion = 1

    public var version = SpatialProject.formatVersion
    public var room: Room
    public var materials: [AcousticMaterial]
    public var physicalMaterials: [PhysicalMaterial]
    public var listener: Listener
    public var sources: [SoundSource] = []
    public var bodies: [SoundingBody] = []
    /// Strikes recorded into the timeline. Export plays them.
    public var strikes: [Strike] = []
    public var clips: [ClipReference] = []
    public var beds: [AmbisonicBed] = []
    public var render = RenderSettings()
    public var timelineSeconds = 30.0
    /// Optional, so projects saved before the Haptics workspace still open.
    public var haptics: HapticFeelSettings?

    public init(room: Room, materials: [AcousticMaterial] = MaterialLibrary.acoustic,
                physicalMaterials: [PhysicalMaterial] = MaterialLibrary.physical, listener: Listener) {
        self.room = room; self.materials = materials; self.physicalMaterials = physicalMaterials; self.listener = listener
    }

    public func material(_ id: MaterialID) -> AcousticMaterial? { materials.first { $0.id == id } }
    public func clip(_ id: UUID) -> ClipReference? { clips.first { $0.id == id } }

    /// Sources that sound: muted ones are out and, if any is soloed, only soloed ones are in.
    public var audibleSources: [SoundSource] {
        let anySolo = sources.contains { $0.solo }
        return sources.filter { !$0.muted && (!anySolo || $0.solo) }
    }

    /// A starter project: one room, one centred listener, and a source to hear immediately.
    public static func starter() -> SpatialProject {
        var p = SpatialProject(room: RoomPreset.builtIn[0].room, listener: Listener(position: Vec3(0, 1.6, 1)))
        var s = SoundSource(name: "Source 1", position: Vec3(1.5, 1.5, -1.5), content: .signal(.noiseBursts))
        s.directivity.dipoleWeight = 0.3
        p.sources.append(s)
        return p
    }
}

/// A headphone correction as the listener supplied it: kept as text, so a project carries it and the library parses it.
public struct HeadphoneEQ: Codable, Hashable, Sendable {
    public var name: String
    public var text: String
    public var enabled = true
    public init(name: String, text: String) { self.name = name; self.text = text }
}
