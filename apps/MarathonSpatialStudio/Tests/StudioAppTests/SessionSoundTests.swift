import Foundation
import StudioKit
import Testing
@testable import MarathonSpatialStudio

// The window's own holds and cues, on a silent engine and a recording player.

@MainActor
private func recordingSounds() throws -> (AppSounds, RecordingSoundPlayer) {
    let dir = FileManager.default.temporaryDirectory.appendingPathComponent("studio-app-sounds-\(UUID().uuidString)", isDirectory: true)
    try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
    for cue in AppSoundCue.allCases { try Data([0]).write(to: dir.appendingPathComponent("\(cue.rawValue).caf")) }
    let player = RecordingSoundPlayer()
    return (AppSounds(player: player, files: AppSoundFiles(directory: dir), settings: { AppSoundSettings() }, systemUISounds: { true }), player)
}

@MainActor
@Test func aPlayingWindowHoldsEveryCue() throws {
    let (sounds, player) = try recordingSounds()
    let session = ProjectSession(engine: UnavailableEngine(reason: "Tests make no sound."), sounds: sounds)
    session.isPlaying = true
    #expect(sounds.activeHolds == [.transport])
    #expect(!sounds.play(.exportComplete))
    session.alert = "Something failed"
    #expect(player.cues.isEmpty, "not even an error while the transport plays")
    session.isPlaying = false
    session.alert = nil
    session.alert = "Something failed again"
    #expect(player.cues == [.error])
}

@MainActor
@Test func measurementsInAWindowHoldTheCues() throws {
    let (sounds, _) = try recordingSounds()
    let session = ProjectSession(engine: UnavailableEngine(reason: "Tests make no sound."), sounds: sounds)
    session.holdSounds(.headTrackerCalibration, true)
    #expect(!sounds.play(.renderComplete))
    session.holdSounds(.headTrackerCalibration, false)
    session.holdSounds(.measurement, true)
    #expect(!sounds.play(.renderComplete))
    session.holdSounds(.measurement, false)
    #expect(sounds.play(.renderComplete))
}

@MainActor
@Test func aClosedWindowLeavesNoHoldBehind() throws {
    let (sounds, _) = try recordingSounds()
    var session: ProjectSession? = ProjectSession(engine: UnavailableEngine(reason: "Tests make no sound."), sounds: sounds)
    session?.isPlaying = true
    #expect(sounds.isHeld)
    session = nil
    #expect(!sounds.isHeld)
}

@MainActor
@Test func saveMenuActionsAreTheDocumentsOwn() {
    #expect(SaveCues.saveActions.contains("saveDocument:"))
    #expect(!SaveCues.saveActions.contains("autosaveDocument:"))
}
