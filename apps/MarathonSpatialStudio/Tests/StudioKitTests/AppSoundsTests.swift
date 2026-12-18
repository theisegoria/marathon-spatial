import Foundation
import StudioKit
import Testing

// Interface cues: which files are found, the settings, the 80 ms debounce, the holds and the save confirmation. A recording player
// stands in for the speaker, so nothing here makes a sound.

/// A clock the test moves by hand.
@MainActor
private final class ManualClock {
    var now = ContinuousClock.now
    func advance(_ d: Duration) { now = now.advanced(by: d) }
}

private func soundsDirectory(with cues: [AppSoundCue: String]) throws -> URL {
    let dir = FileManager.default.temporaryDirectory.appendingPathComponent("studio-sounds-\(UUID().uuidString)", isDirectory: true)
    try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
    for (cue, ext) in cues { try Data([0]).write(to: dir.appendingPathComponent("\(cue.rawValue).\(ext)")) }
    return dir
}

@MainActor
private func cues(settings: AppSoundSettings = AppSoundSettings(), system: Bool = true, clock: ManualClock = ManualClock(),
                  files: AppSoundFiles? = nil) throws -> (AppSounds, RecordingSoundPlayer) {
    let player = RecordingSoundPlayer()
    let all = try files ?? AppSoundFiles(directory: soundsDirectory(with: Dictionary(uniqueKeysWithValues: AppSoundCue.allCases.map { ($0, "caf") })))
    let sounds = AppSounds(player: player, files: all, settings: { settings }, systemUISounds: { system }, now: { clock.now })
    return (sounds, player)
}

@Test func eachCueResolvesToAFileOrIsReportedMissing() throws {
    let dir = try soundsDirectory(with: [.renderComplete: "caf", .error: "wav"])
    let files = AppSoundFiles(directory: dir)
    #expect(files.found[.renderComplete]?.lastPathComponent == "renderComplete.caf")
    #expect(files.found[.error]?.lastPathComponent == "error.wav")
    #expect(Set(files.missing) == Set(AppSoundCue.allCases).subtracting([.renderComplete, .error]))
    #expect(Set(files.found.keys).union(files.missing).count == AppSoundCue.allCases.count)
    // No folder at all: every cue missing, nothing crashes.
    #expect(AppSoundFiles(directory: nil).missing == AppSoundCue.allCases)
    #expect(AppSoundFiles(directory: dir.appendingPathComponent("absent")).found.isEmpty)
}

@Test func theBundledSoundsFolderIsWhereTheBundleLooks() throws {
    // Scripts/bundle.sh copies Resources/Sounds into the app's Resources/Sounds; AppSoundFiles.inBundle reads that folder.
    let package = URL(fileURLWithPath: #filePath).deletingLastPathComponent().deletingLastPathComponent().deletingLastPathComponent()
    let files = AppSoundFiles(directory: package.appendingPathComponent("Resources/Sounds"))
    for cue in AppSoundCue.allCases {
        #expect((files.found[cue] != nil) != files.missing.contains(cue), "\(cue) is either bundled or reported missing")
    }
    let script = try String(contentsOf: package.appendingPathComponent("Scripts/bundle.sh"), encoding: .utf8)
    #expect(script.contains("Resources/Sounds"))
}

@MainActor
@Test func aMissingFileIsAQuietNoOp() throws {
    let player = RecordingSoundPlayer()
    let sounds = AppSounds(player: player, files: AppSoundFiles(directory: nil), settings: { AppSoundSettings() }, systemUISounds: { true })
    #expect(!sounds.play(.exportComplete))
    #expect(player.played.isEmpty)
    #expect(player.loaded?.missing.count == AppSoundCue.allCases.count)
}

@MainActor
@Test func aBurstOfOneCuePlaysOncePer80Milliseconds() throws {
    let clock = ManualClock()
    let (sounds, player) = try cues(clock: clock)
    #expect(sounds.play(.error))
    clock.advance(.milliseconds(30))
    #expect(!sounds.play(.error))
    #expect(sounds.play(.exportComplete), "another cue is not held back by the first")
    clock.advance(.milliseconds(40))
    #expect(!sounds.play(.error))
    clock.advance(.milliseconds(15))
    #expect(sounds.play(.error))
    #expect(player.cues == [.error, .exportComplete, .error])
}

@MainActor
@Test func theSettingsGatePlayback() throws {
    #expect(try cues(settings: AppSoundSettings(enabled: false)).0.play(.projectSaved) == false)
    #expect(try cues(settings: AppSoundSettings(volume: 0)).0.play(.projectSaved) == false)
    // The Mac's interface sounds are off: silent until the user turns sounds on in the app.
    #expect(try cues(system: false).0.play(.projectSaved) == false)
    #expect(try cues(settings: AppSoundSettings(chosenInApp: true), system: false).0.play(.projectSaved))
    let (sounds, player) = try cues(settings: AppSoundSettings(volume: 0.35))
    #expect(sounds.play(.projectSaved))
    #expect(player.played.first?.volume == 0.35)
    // Defaults: on, at 0.6.
    let defaults = UserDefaults(suiteName: "studio-sound-settings-\(UUID().uuidString)")!
    #expect(AppSoundSettings.read(defaults) == AppSoundSettings(enabled: true, volume: 0.6, chosenInApp: false))
    defaults.set(false, forKey: AppSoundSettings.enabledKey)
    defaults.set(0.2, forKey: AppSoundSettings.volumeKey)
    #expect(AppSoundSettings.read(defaults) == AppSoundSettings(enabled: false, volume: 0.2, chosenInApp: false))
}

@Test func theSystemInterfaceSoundSettingIsReadFromTheGlobalDomain() {
    let defaults = UserDefaults(suiteName: "studio-global-\(UUID().uuidString)")!
    #expect(SystemUISounds.enabled(defaults), "absent means on")
    defaults.set(0, forKey: SystemUISounds.key)
    #expect(!SystemUISounds.enabled(defaults))
    defaults.set(1, forKey: SystemUISounds.key)
    #expect(SystemUISounds.enabled(defaults))
}

@MainActor
@Test func noCueWhileTheTransportPlaysOrAMeasurementRuns() throws {
    let (sounds, player) = try cues()
    final class Window {}
    let a = Window(), b = Window()
    for reason in SoundHold.allCases {
        sounds.hold(reason, by: a, true)
        #expect(!sounds.play(.exportComplete), "\(reason) holds every cue")
        sounds.hold(reason, by: a, false)
    }
    // Two windows: one playing keeps the other's cue quiet too, until it stops.
    sounds.hold(.transport, by: a, true)
    sounds.hold(.measurement, by: b, true)
    sounds.hold(.measurement, by: b, false)
    #expect(!sounds.play(.renderComplete))
    #expect(sounds.activeHolds == [.transport])
    sounds.release(a)
    #expect(!sounds.isHeld)
    #expect(sounds.play(.renderComplete))
    #expect(player.cues == [.renderComplete])
}

@Test func aSaveIsConfirmedOnlyWhenTheUserAskedForIt() {
    let t0 = ContinuousClock.now
    var policy = SaveCuePolicy()
    do { let wrote = policy.wrote(at: t0); #expect(!wrote, "an autosave with no Save asked for") }
    policy.saveRequested(at: t0)
    do { let wrote = policy.wrote(at: t0.advanced(by: .milliseconds(300))); #expect(wrote) }
    do { let wrote = policy.wrote(at: t0.advanced(by: .milliseconds(400))); #expect(!wrote, "one request, one cue") }
    policy.saveRequested(at: t0)
    do { let wrote = policy.wrote(at: t0.advanced(by: .seconds(3))); #expect(!wrote, "a stale request") }
    // Save opened a panel: the request waits for it, then two seconds more.
    policy.saveRequested(at: t0)
    policy.panel(open: true, at: t0.advanced(by: .milliseconds(100)))
    do { let wrote = policy.wrote(at: t0.advanced(by: .seconds(30))); #expect(wrote) }
    policy.saveRequested(at: t0)
    policy.panel(open: true, at: t0.advanced(by: .milliseconds(100)))
    policy.panel(open: false, at: t0.advanced(by: .seconds(20)))
    do { let wrote = policy.wrote(at: t0.advanced(by: .seconds(21))); #expect(wrote) }
    // A sheet opened long after a request (an export, say) does not keep the request alive.
    policy.saveRequested(at: t0)
    policy.panel(open: true, at: t0.advanced(by: .seconds(5)))
    do { let wrote = policy.wrote(at: t0.advanced(by: .seconds(6))); #expect(!wrote) }
}

// MARK: The calibration run's cues

/// A calibration that accepts every recording and reports a fixed take.
private final class FakeAnalyser: CalibrationAnalysing, @unchecked Sendable {
    let sampleRate = 48000.0, channels = 2
    let signal = [Float](repeating: 0.1, count: 960)
    let recordingFrames = 600
    var recordings = 0
    var failAnalysis = false
    func add(recording mono: [Float]) throws -> CalibrationTake {
        recordings += 1
        return CalibrationTake(latencySeconds: 0.01, confidence: 9, snrDB: [40, 41])
    }
    func removeLast() { recordings -= 1 }
    func analyse(target: CalibrationTarget, tiltDBPerOctave: Double) throws -> SpeakerCalibration {
        if failAnalysis { throw CocoaError(.featureUnsupported) }
        var c = SpeakerCalibration()
        c.target = target
        c.recordings = recordings
        c.speakers = [SpeakerChannelCorrection(), SpeakerChannelCorrection()]
        return c
    }
}

/// Plays nothing: while the "sweep" runs it checks that every cue is held, then returns silence.
private struct WatchingRecorder: CalibrationRecorder {
    let sounds: AppSounds
    let log: Log
    final class Log: @unchecked Sendable { var heldDuringSweep: [Bool] = []; var cueDuringSweep: [Bool] = [] }

    func playAndRecord(_ interleaved: [Float], channels: Int, sampleRate: Double, frames: Int) async throws -> [Float] {
        await MainActor.run {
            log.heldDuringSweep.append(sounds.isHeld)
            log.cueDuringSweep.append(sounds.play(.projectSaved))
        }
        try await Task.sleep(for: .milliseconds(5))
        return [Float](repeating: 0, count: frames)
    }
}

private struct FailingRecorder: CalibrationRecorder {
    func playAndRecord(_ interleaved: [Float], channels: Int, sampleRate: Double, frames: Int) async throws -> [Float] {
        throw CocoaError(.fileReadNoPermission)
    }
}

@MainActor
@Test func calibrationCuesPlayOnlyAfterEachSweepHasStopped() async throws {
    let clock = ManualClock()
    let (sounds, player) = try cues(clock: clock)
    let log = WatchingRecorder.Log()
    let run = CalibrationRun(analyser: FakeAnalyser(), recorder: WatchingRecorder(sounds: sounds, log: log), sounds: sounds)
    #expect(!run.canAnalyse)
    await run.measureNextPosition()
    clock.advance(.seconds(10))  // a real position takes about ten seconds; the 80 ms debounce never joins two
    await run.measureNextPosition()
    clock.advance(.seconds(1))
    #expect(log.heldDuringSweep == [true, true])
    #expect(log.cueDuringSweep == [false, false], "a save confirmation during a sweep stays silent")
    #expect(!sounds.isHeld)
    #expect(run.takes.count == 2 && run.phase == .ready)
    #expect(player.cues == [.calibrationStepDone, .calibrationStepDone])
    run.redoLastPosition()
    #expect(run.takes.count == 1)
    run.target = .flat
    await run.analyse()
    #expect(run.phase == .finished && run.result?.target == .flat && run.result?.recordings == 1)
    #expect(player.cues.last == .calibrationComplete)
    run.end()
    #expect(!sounds.isHeld)
}

@MainActor
@Test func aFailedSweepReleasesTheHoldAndSaysSo() async throws {
    let (sounds, player) = try cues()
    let run = CalibrationRun(analyser: FakeAnalyser(), recorder: FailingRecorder(), sounds: sounds)
    await run.measureNextPosition()
    guard case .failed = run.phase else { Issue.record("expected a failure, got \(run.phase)"); return }
    #expect(!sounds.isHeld)
    #expect(player.cues == [.error])
    #expect(run.takes.isEmpty)
}

@MainActor
@Test func noCueWhileTheTransportPlaysEvenWhenAMeasurementEnds() async throws {
    let (sounds, player) = try cues()
    final class Window {}
    let window = Window()
    sounds.hold(.transport, by: window, true)
    let run = CalibrationRun(analyser: FakeAnalyser(), recorder: WatchingRecorder(sounds: sounds, log: .init()), sounds: sounds)
    await run.measureNextPosition()
    #expect(player.cues.isEmpty)
    #expect(sounds.activeHolds == [.transport])
}

// MARK: Documents

@Test func renderSettingsFromBeforeCalibrationAndAdvancedStillOpen() throws {
    // A render block as an older build wrote it: none of the new fields.
    let old = #"{"output":"stereo","reflectionOrder":2,"earlyReflections":true,"lateReverb":false,"reverbTrimDB":-3,"masterGainDB":-6,"limiter":true}"#
    let r = try JSONDecoder().decode(RenderSettings.self, from: Data(old.utf8))
    #expect(r.speakerCalibration == nil && r.advanced == nil)
    #expect(r.advancedSettings == AdvancedRenderSettings())
    #expect(r.output == .stereo && r.reflectionOrder == 2)
    // Eight-band reflections are the default for a new project only: an older document keeps three bands.
    #expect(r.octaveReflections == nil && RenderSettings().octaveReflections == true)
    // A calibration or advanced block with fields missing or unknown takes the defaults.
    let partial = #"{"output":"stereo","reflectionOrder":3,"earlyReflections":true,"lateReverb":true,"reverbTrimDB":0,"masterGainDB":0,"limiter":true,"speakerCalibration":{"channels":3,"target":"someday"},"advanced":{"ambisonicOrder":12}}"#
    let p = try JSONDecoder().decode(RenderSettings.self, from: Data(partial.utf8))
    #expect(p.speakerCalibration?.channels == 3 && p.speakerCalibration?.target == .inRoom && p.speakerCalibration?.enabled == true)
    #expect(p.speakerCalibration?.speakers.isEmpty == true)
    #expect(p.advancedSettings.ambisonicOrder == 7 && p.advancedSettings.decoder == .libraryDefault)
}

@Test func aCalibrationAppliesOnlyToSpeakerOutputs() {
    var c = SpeakerCalibration()
    c.speakers = [SpeakerChannelCorrection(delaySeconds: 0.0012), SpeakerChannelCorrection()]
    #expect(c.applies(to: .stereo) && c.applies(to: .speakers3D))
    #expect(!c.applies(to: .binaural) && !c.applies(to: .appleSpatial))
    #expect(abs(c.alignmentMilliseconds - 1.2) < 1e-9)
    c.enabled = false
    #expect(!c.applies(to: .stereo))
    // A headphone reference never picks up a speaker correction; a speaker reference keeps it.
    var r = RenderSettings()
    r.speakerCalibration = c
    r.output = .binaural
    #expect(r.referenceStereo().speakerCalibration == nil)
    r.output = .speakers3D
    #expect(r.referenceStereo().speakerCalibration == c)
}

/// Plays a "sweep" that lasts until it is cancelled.
private struct EndlessRecorder: CalibrationRecorder {
    func playAndRecord(_ interleaved: [Float], channels: Int, sampleRate: Double, frames: Int) async throws -> [Float] {
        while true { try await Task.sleep(for: .milliseconds(5)) }
    }
}

@MainActor
@Test func closingTheCalibrationStopsTheSweepWithoutACue() async throws {
    let (sounds, player) = try cues()
    let run = CalibrationRun(analyser: FakeAnalyser(), recorder: EndlessRecorder(), sounds: sounds)
    run.startMeasuring()
    try await Task.sleep(for: .milliseconds(30))
    #expect(sounds.isHeld)
    run.end()
    #expect(!sounds.isHeld)
    try await Task.sleep(for: .milliseconds(50))
    #expect(player.cues.isEmpty, "neither a step cue nor an error after closing")
    #expect(run.takes.isEmpty && run.phase == .ready)
}
