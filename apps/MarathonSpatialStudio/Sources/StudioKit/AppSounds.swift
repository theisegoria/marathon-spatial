import Foundation

/// The app's own interface sounds: a few short cues for finished work and failures. They play on the Mac's default output through
/// the system's audio, never through the spatial engine, and never while the app is playing or measuring sound.
public enum AppSoundCue: String, CaseIterable, Sendable, Identifiable {
    case renderComplete, exportComplete, calibrationStepDone, calibrationComplete, projectSaved, error
    public var id: String { rawValue }
}

/// Where each cue's file is: `<resources>/Sounds/<cue>.caf` (or `.wav`). A cue without a file is reported missing and stays silent.
public struct AppSoundFiles: Sendable, Equatable {
    public static let extensions = ["caf", "wav"]
    public var found: [AppSoundCue: URL]
    public var missing: [AppSoundCue]

    public init(directory: URL?) {
        var found: [AppSoundCue: URL] = [:]
        var missing: [AppSoundCue] = []
        for cue in AppSoundCue.allCases {
            let url = directory.flatMap { dir in
                Self.extensions.lazy.map { dir.appendingPathComponent("\(cue.rawValue).\($0)") }
                    .first { FileManager.default.isReadableFile(atPath: $0.path) }
            }
            if let url { found[cue] = url } else { missing.append(cue) }
        }
        self.found = found
        self.missing = missing
    }

    /// The bundle's `Resources/Sounds`; Scripts/bundle.sh copies them there.
    public static func inBundle(_ bundle: Bundle = .main) -> AppSoundFiles {
        AppSoundFiles(directory: bundle.resourceURL?.appendingPathComponent("Sounds", isDirectory: true))
    }
}

/// Plays a cue. The app's player preloads the files; tests and previews use a silent or recording one.
@MainActor
public protocol AppSoundPlayer: AnyObject {
    func load(_ files: AppSoundFiles)
    func play(_ cue: AppSoundCue, volume: Float)
}

/// Makes no sound: for tests, previews and builds without the files.
@MainActor
public final class SilentSoundPlayer: AppSoundPlayer {
    public init() {}
    public func load(_ files: AppSoundFiles) {}
    public func play(_ cue: AppSoundCue, volume: Float) {}
}

/// Remembers what it was asked to play and makes no sound. For tests.
@MainActor
public final class RecordingSoundPlayer: AppSoundPlayer {
    public private(set) var played: [(cue: AppSoundCue, volume: Float)] = []
    public private(set) var loaded: AppSoundFiles?
    public init() {}
    public func load(_ files: AppSoundFiles) { loaded = files }
    public func play(_ cue: AppSoundCue, volume: Float) { played.append((cue, volume)) }
    public var cues: [AppSoundCue] { played.map(\.cue) }
}

/// Why cues are held back right now. Each window holds its own reasons; any hold silences every cue.
public enum SoundHold: String, Hashable, Sendable, CaseIterable {
    /// The transport is playing the scene.
    case transport
    /// A calibration sweep, a listening test or any other measurement or capture of sound.
    case measurement
    /// The head tracker is finding where the listener sits.
    case headTrackerCalibration
}

/// The user's choices, as Settings stores them.
public struct AppSoundSettings: Sendable, Equatable {
    public static let enabledKey = "soundEffectsEnabled"
    public static let volumeKey = "soundEffectsVolume"
    /// Set once the user has flipped "Play sound effects" in the app: then it wins over the system's interface-sound setting.
    public static let chosenKey = "soundEffectsChosenInApp"
    public static let defaultVolume = 0.6

    public var enabled = true
    public var volume = AppSoundSettings.defaultVolume
    public var chosenInApp = false

    public init(enabled: Bool = true, volume: Double = AppSoundSettings.defaultVolume, chosenInApp: Bool = false) {
        self.enabled = enabled; self.volume = volume; self.chosenInApp = chosenInApp
    }

    public static func read(_ defaults: UserDefaults) -> AppSoundSettings {
        AppSoundSettings(enabled: defaults.object(forKey: enabledKey) as? Bool ?? true,
                         volume: defaults.object(forKey: volumeKey) as? Double ?? defaultVolume,
                         chosenInApp: defaults.bool(forKey: chosenKey))
    }

    /// With the system's "Play user interface sound effects" off, the app stays silent unless the user turned sounds on here.
    public func allowsPlayback(systemUISounds: Bool) -> Bool {
        enabled && volume > 0 && (systemUISounds || chosenInApp)
    }
}

public enum SystemUISounds {
    public static let key = "com.apple.sound.uiaudio.enabled"
    /// System Settings, Sound, "Play user interface sound effects". On when the key is absent, as on a new Mac.
    public static func enabled(_ global: UserDefaults? = UserDefaults(suiteName: UserDefaults.globalDomain)) -> Bool {
        guard let value = global?.object(forKey: key) else { return true }
        return (value as? NSNumber)?.boolValue ?? true
    }
}

/// Decides whether a cue plays: the settings, the holds and an 80 ms debounce per cue, then the player.
@MainActor
public final class AppSounds {
    public static let minimumInterval: Duration = .milliseconds(80)

    public let files: AppSoundFiles
    private let player: AppSoundPlayer
    private let settings: () -> AppSoundSettings
    private let systemUISounds: () -> Bool
    private let now: () -> ContinuousClock.Instant
    private var lastPlayed: [AppSoundCue: ContinuousClock.Instant] = [:]
    private var holds: [ObjectIdentifier: Set<SoundHold>] = [:]

    public init(player: AppSoundPlayer, files: AppSoundFiles, settings: @escaping () -> AppSoundSettings,
                systemUISounds: @escaping () -> Bool = { SystemUISounds.enabled() }, now: @escaping () -> ContinuousClock.Instant = { .now }) {
        self.player = player
        self.files = files
        self.settings = settings
        self.systemUISounds = systemUISounds
        self.now = now
        player.load(files)
    }

    /// Silent everywhere, for previews and tests that do not care.
    public static func silent() -> AppSounds {
        AppSounds(player: SilentSoundPlayer(), files: AppSoundFiles(directory: nil), settings: { AppSoundSettings(enabled: false) })
    }

    /// Starts or ends one reason, for one owner (a window), to keep every cue quiet.
    public func hold(_ reason: SoundHold, by owner: AnyObject, _ on: Bool) {
        let key = ObjectIdentifier(owner)
        var reasons = holds[key] ?? []
        if on { reasons.insert(reason) } else { reasons.remove(reason) }
        holds[key] = reasons.isEmpty ? nil : reasons
    }

    /// Drops everything an owner held, as when its window closes.
    public func release(_ owner: AnyObject) { holds[ObjectIdentifier(owner)] = nil }

    public var activeHolds: Set<SoundHold> { holds.values.reduce(into: []) { $0.formUnion($1) } }
    public var isHeld: Bool { !holds.isEmpty }

    /// Plays the cue unless something holds it back. Returns whether it played. A missing file is a quiet no-op.
    @discardableResult
    public func play(_ cue: AppSoundCue) -> Bool {
        guard holds.isEmpty, files.found[cue] != nil else { return false }
        let s = settings()
        guard s.allowsPlayback(systemUISounds: systemUISounds()) else { return false }
        let t = now()
        if let last = lastPlayed[cue], last.duration(to: t) < Self.minimumInterval { return false }
        lastPlayed[cue] = t
        player.play(cue, volume: Float(min(max(s.volume, 0), 1)))
        return true
    }
}

/// When a write follows a deliberate Save, the save is confirmed with a cue; autosaves stay quiet. A request lasts two seconds, or
/// for as long as a save panel is open plus two seconds after it closes.
public struct SaveCuePolicy: Sendable {
    public static let window: Duration = .seconds(2)
    private var requested: ContinuousClock.Instant?
    private var panelOpen = false

    public init() {}

    public mutating func saveRequested(at t: ContinuousClock.Instant) { requested = t }
    /// A sheet opened or closed. Only one that opens within the window of a request (the save panel it brought up) extends it.
    public mutating func panel(open: Bool, at t: ContinuousClock.Instant) {
        if open {
            panelOpen = requested.map { $0.duration(to: t) <= Self.window } ?? false
        } else {
            if panelOpen, requested != nil { requested = t }
            panelOpen = false
        }
    }

    /// A document was written at `t`: true when it answers a request, which it then uses up.
    public mutating func wrote(at t: ContinuousClock.Instant) -> Bool {
        guard let r = requested else { return false }
        let fresh = panelOpen || r.duration(to: t) <= Self.window
        requested = nil
        return fresh
    }
}
