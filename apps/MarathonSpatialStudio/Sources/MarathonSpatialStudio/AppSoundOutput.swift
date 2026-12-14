import AppKit
import AVFAudio
import StudioKit
import SwiftUI

/// The interface cues' player: one AVAudioPlayer per cue, read into memory and prepared in advance (AVAudioPlayer.init(data:),
/// prepareToPlay()), on the system's default output. It never touches the Marathon Spatial engine or a measurement device.
@MainActor
final class SystemSoundOutput: AppSoundPlayer {
    private var players: [AppSoundCue: AVAudioPlayer] = [:]

    func load(_ files: AppSoundFiles) {
        players = [:]
        for (cue, url) in files.found {
            // A file that does not decode is the same as a missing one: silent, and no log for each play.
            guard let data = try? Data(contentsOf: url), let player = try? AVAudioPlayer(data: data) else { continue }
            player.prepareToPlay()
            players[cue] = player
        }
    }

    func play(_ cue: AppSoundCue, volume: Float) {
        guard let player = players[cue] else { return }
        if player.isPlaying { player.currentTime = 0 }
        player.volume = volume
        player.play()
    }
}

extension AppSounds {
    /// The app's one set of cues, from the bundle's Resources/Sounds, gated by the Settings choices.
    static let shared = AppSounds(player: SystemSoundOutput(), files: .inBundle(), settings: { AppSoundSettings.read(.standard) })
}

/// Settings, Sounds: "Play sound effects" and its volume.
struct SoundSettingsSection: View {
    @AppStorage(AppSoundSettings.enabledKey) private var enabled = true
    @AppStorage(AppSoundSettings.volumeKey) private var volume = AppSoundSettings.defaultVolume
    @AppStorage(AppSoundSettings.chosenKey) private var chosenInApp = false
    var systemUISounds: Bool = SystemUISounds.enabled()
    var missing: [AppSoundCue] = AppSounds.shared.files.missing

    var body: some View {
        Section("Sounds") {
            // Off while the Mac's interface sounds are off, until it is turned on here.
            Toggle("Play sound effects", isOn: Binding(get: { enabled && (systemUISounds || chosenInApp) },
                                                       set: { enabled = $0; chosenInApp = true }))
            LabeledContent("Volume") {
                Slider(value: $volume, in: 0...1) { Text("Sound effects volume") } minimumValueLabel: {
                    Image(systemName: "speaker.fill").accessibilityHidden(true)
                } maximumValueLabel: {
                    Image(systemName: "speaker.wave.3.fill").accessibilityHidden(true)
                }
                .labelsHidden()
            }
            .disabled(!(enabled && (systemUISounds || chosenInApp)))
            Text(caption).font(.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
        }
    }

    private var caption: String {
        var text = "A short sound when an export or a measurement finishes, when you save, and when something fails. "
            + "Never while the scene plays or a measurement runs, and never through the spatial engine."
        if !systemUISounds, !chosenInApp {
            text += " Your Mac's “Play user interface sound effects” is off, so the studio stays quiet until you turn this on."
        }
        if missing.count == AppSoundCue.allCases.count {
            text += " This build has no sound files."
        }
        return text
    }
}

/// Confirms a deliberate Save with the projectSaved cue, and keeps autosaves quiet: a document write counts only when it follows
/// the Save or Save As menu command (or its shortcut) within two seconds, or the save panel that command opened.
@MainActor
final class SaveCues {
    static let shared = SaveCues()
    private var policy = SaveCuePolicy()
    private var observers: [NSObjectProtocol] = []
    static let saveActions: Set<String> = ["saveDocument:", "saveDocumentAs:", "save:"]

    /// Starts watching the menu once; later calls do nothing.
    func start() {
        guard observers.isEmpty else { return }
        let center = NotificationCenter.default
        observers.append(center.addObserver(forName: NSMenu.didSendActionNotification, object: nil, queue: .main) { note in
            let action = (note.userInfo?["MenuItem"] as? NSMenuItem)?.action.map(NSStringFromSelector)
            MainActor.assumeIsolated { if let action, Self.saveActions.contains(action) { SaveCues.shared.saveRequested() } }
        })
        observers.append(center.addObserver(forName: NSWindow.willBeginSheetNotification, object: nil, queue: .main) { _ in
            MainActor.assumeIsolated { SaveCues.shared.policy.panel(open: true, at: .now) }
        })
        observers.append(center.addObserver(forName: NSWindow.didEndSheetNotification, object: nil, queue: .main) { _ in
            MainActor.assumeIsolated { SaveCues.shared.policy.panel(open: false, at: .now) }
        })
    }

    func saveRequested() { policy.saveRequested(at: .now) }

    /// A project was written; plays the cue when the write answers a Save.
    func documentWritten() {
        if policy.wrote(at: .now) { AppSounds.shared.play(.projectSaved) }
    }
}
