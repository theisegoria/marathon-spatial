import CStudioBridge
import Foundation
import StudioKit
import StudioRender
import Testing

// Everything here renders into memory through the library. This target links no output library, so it cannot open a device.
// Each test compares two renders of one scene, so it pins what the wiring does and not how anything sounds.

private let rate = 48000.0

private func store() -> ClipStore {
    ClipStore(directory: FileManager.default.temporaryDirectory.appendingPathComponent("studio-render-tests-\(UUID().uuidString)"))
}

private func render(_ project: SpatialProject, seconds: Double, store clips: ClipStore? = nil, headTracked: Bool = false) async throws -> [Float] {
    var configuration = try await ProjectCompiler.configuration(project: project, store: clips ?? store(), sampleRate: rate)
    configuration.headTracked = headTracked
    let snapshot = project
    let request = RenderRequest(startSeconds: 0, durationSeconds: seconds, blockFrames: 1024,
                                frame: { ProjectCompiler.frame(project: snapshot, time: $0) },
                                strikes: project.strikes.sorted { $0.timeSeconds < $1.timeSeconds })
    var out: [Float] = []
    try OfflineRender.run(configuration, request) { out += $0.samples }
    return out
}

private func energy(_ stereo: [Float], from: Double, to: Double) -> Double {
    let a = Int(from * rate) * 2, b = min(Int(to * rate) * 2, stereo.count)
    return stride(from: a, to: b, by: 1).reduce(0.0) { $0 + Double(stereo[$1]) * Double(stereo[$1]) }
}

private func firstFrame(_ stereo: [Float], above level: Float) -> Int? {
    stereo.firstIndex { abs($0) > level }.map { $0 / 2 }
}

/// One click from a corner of a hard room.
private func room(width: Double = 12, depth: Double = 16, height: Double = 6) -> SpatialProject {
    var p = SpatialProject(room: .shoebox(width: width, depth: depth, height: height, walls: "concrete", floor: "concrete", ceiling: "concrete"),
                           listener: Listener(position: Vec3(0, 1.6, 4)))
    var s = SoundSource(name: "click", position: Vec3(2, 1.6, -3), content: .signal(.clickTrain))
    s.loops = false
    s.doppler = false
    p.sources.append(s)
    p.render.limiter = false
    return p
}

@Test func lateReverbAddsATailAndTheTrimScalesIt() async throws {
    var dry = room()
    dry.render.lateReverb = false
    dry.render.earlyReflections = false
    var wet = dry
    wet.render.lateReverb = true
    var quiet = wet
    quiet.render.reverbTrimDB = -12

    let a = try await render(dry, seconds: 0.45), b = try await render(wet, seconds: 0.45), c = try await render(quiet, seconds: 0.45)
    // The first click is over well before this window, and the second has not reached it.
    let tailDry = energy(a, from: 0.2, to: 0.24), tailWet = energy(b, from: 0.2, to: 0.24), tailQuiet = energy(c, from: 0.2, to: 0.24)
    #expect(tailDry < 1e-9)
    #expect(tailWet > 1e-6)
    #expect(abs(10 * log10(tailQuiet / tailWet) + 12) < 1)
}

@Test func reflectionsCountFromTheDirectSoundAtAnyDistance() async throws {
    // 34 m apart. A delay counted from emission would put the first reflection about 100 ms behind the direct sound.
    var off = SpatialProject(room: .shoebox(width: 5, depth: 60, height: 4, walls: "concrete", floor: "concrete", ceiling: "concrete"),
                             listener: Listener(position: Vec3(0, 1.6, 17)))
    var s = SoundSource(name: "click", position: Vec3(0, 1.6, -17), content: .signal(.clickTrain))
    s.loops = false
    s.doppler = false
    s.airAbsorption = false
    off.sources.append(s)
    off.render.limiter = false
    off.render.lateReverb = false
    off.render.earlyReflections = false
    var on = off
    on.render.earlyReflections = true

    let dry = try await render(off, seconds: 0.2), wet = try await render(on, seconds: 0.2)
    let direct = try #require(firstFrame(dry, above: 1e-4))
    let added = zip(wet, dry).map { $0 - $1 }
    let first = try #require(firstFrame(added, above: 1e-5))
    #expect(direct > Int(0.09 * rate))
    #expect(first >= direct - 256)
    #expect(Double(first - direct) / rate < 0.02)
}

@Test func aBlockInTheWayQuietensTheDirectSound() async throws {
    var clear = room()
    clear.render.lateReverb = false
    clear.render.earlyReflections = false
    var blocked = clear
    blocked.room.blocks.append(Block(name: "wall", center: Vec3(1, 1.6, 0.5), size: Vec3(6, 3, 0.4), material: "concrete"))

    let a = try await render(clear, seconds: 0.1), b = try await render(blocked, seconds: 0.1)
    #expect(energy(b, from: 0, to: 0.1) < 0.5 * energy(a, from: 0, to: 0.1))
}

@Test func aStruckBodySoundsAtItsTimeAndExcitesTheRoom() async throws {
    var dry = room()
    dry.sources = []
    let body = SoundingBody(name: "plate", material: "steel", position: Vec3(1, 1.2, 1), size: Vec3(0.6, 0.4, 0.004))
    dry.bodies = [body]
    dry.strikes = [Strike(body: body.id, timeSeconds: 0.1, u: 0.3, v: 0.4, impulseNs: 1, contactSeconds: 1e-4)]
    dry.render.lateReverb = false
    dry.render.earlyReflections = false
    var wet = dry
    wet.render.lateReverb = true
    wet.render.earlyReflections = true

    let a = try await render(dry, seconds: 0.5), b = try await render(wet, seconds: 0.5)
    #expect(energy(a, from: 0, to: 0.09) == 0)
    #expect(energy(a, from: 0.1, to: 0.2) > 1e-6)
    #expect(energy(b, from: 0.2, to: 0.5) > energy(a, from: 0.2, to: 0.5))
}

/// To -120 dB, not to the bit: two runs in one process have differed by about 1e-7 at most, with the room's simulator off as well.
@Test func threeDSpeakersRunTheBinauralRenderThroughTheCanceller() async throws {
    var headphones = room()
    headphones.render.earlyReflections = false
    headphones.render.lateReverb = false
    var speakers = headphones
    speakers.render.output = .speakers3D
    let binaural = try await render(headphones, seconds: 0.5), cancelled = try await render(speakers, seconds: 0.5)
    #expect(binaural.count == cancelled.count)
    #expect(cancelled.allSatisfy { $0.isFinite } && energy(cancelled, from: 0.1, to: 0.5) > 0)
    // The canceller feeds each speaker from both channels, so the speakers differ from the headphone signal.
    let difference = zip(binaural, cancelled).map { Double(abs($0 - $1)) }.max() ?? 0
    #expect(difference > 1e-3)
    // The same canceller twice gives the same samples.
    let again = try await render(speakers, seconds: 0.5)
    #expect((zip(cancelled, again).map { abs($0 - $1) }.max() ?? 1) < 1e-6)
}

@Test func anExportRepeats() async throws {
    let p = room()
    let a = try await render(p, seconds: 0.5), b = try await render(p, seconds: 0.5)
    #expect(a.count == b.count)
    #expect((zip(a, b).map { abs($0 - $1) }.max() ?? 1) < 1e-6)
}

@Test func theSimulatorSeesTheDocumentsRoom() async throws {
    let p = room(width: 10, depth: 8, height: 4)
    let configuration = try await ProjectCompiler.configuration(project: p, store: store(), sampleRate: rate)
    let instance = try EngineInstance(rate: rate, limiter: false)
    try instance.apply(configuration)
    try instance.tickAcoustics(ProjectCompiler.frame(project: p, time: 0), seconds: 1.0 / 60)
    let measured = try #require(instance.measuredRoom())
    #expect(abs(measured.volume - 320) < 1)
    #expect(measured.t60Seconds.count == AcousticMaterial.bandsHz.count)
    let estimate = RoomAcoustics.reverb(room: p.room, materials: p.materials)
    #expect(measured.midSeconds > 0.5 * estimate.midSeconds && measured.midSeconds < 2 * estimate.midSeconds)
}

// Haptics: the converter through the Swift wrapper.
private func bursts(left: Float, right: Float) -> [Float] {
    var stereo = [Float](repeating: 0, count: Int(rate) * 2)
    for n in 0..<Int(rate) where (n % 9600) < 1200 {
        let s = Float(sin(2 * Double.pi * 1800 * Double(n) / rate)) * 0.6
        stereo[2 * n] = left * s
        stereo[2 * n + 1] = right * s
    }
    return stereo
}

@Test func soundBecomesVibrationForTwoHands() throws {
    let take = try HapticRender.convert(stereo: bursts(left: 1, right: 1), sampleRate: rate, settings: HapticFeelSettings())
    #expect(take.left.count == Int(rate) && take.right == take.left)
    #expect(take.onsets == 5)
    #expect(take.peak > 0.2 && take.peak <= 0.95)
    #expect(abs(take.balance) < 1e-9)
}

@Test func aSoundToTheRightLeansIntoTheRightHand() throws {
    var settings = HapticFeelSettings()
    let leaning = try HapticRender.convert(stereo: bursts(left: 0.2, right: 1), sampleRate: rate, settings: settings)
    #expect(leaning.balance > 0.5)
    settings.spread = 0
    #expect(abs(try HapticRender.convert(stereo: bursts(left: 0.2, right: 1), sampleRate: rate, settings: settings).balance) < 1e-6)
}

@Test func hapticSettingsReachTheConverter() throws {
    var settings = HapticFeelSettings()
    settings.character = .voice
    #expect(try HapticRender.convert(stereo: bursts(left: 1, right: 1), sampleRate: rate, settings: settings).peak == 0)
    settings.character = .general
    let full = try HapticRender.convert(stereo: bursts(left: 1, right: 1), sampleRate: rate, settings: settings)
    settings.hits = 0
    let noHits = try HapticRender.convert(stereo: bursts(left: 1, right: 1), sampleRate: rate, settings: settings)
    #expect(noHits.onsets == 0 && noHits.peak < full.peak)
    settings.strength = 0
    #expect(try HapticRender.convert(stereo: bursts(left: 1, right: 1), sampleRate: rate, settings: settings).peak == 0)
}

@Test func aProjectRendersToATake() async throws {
    var p = SpatialProject.starter()
    p.render.output = .binaural
    let stereo = try await render(p, seconds: 1)
    let take = try HapticRender.convert(stereo: stereo, sampleRate: rate, settings: HapticFeelSettings())
    #expect(take.seconds == 1 && take.peak > 0 && take.onsets > 0)
}

@Test func virtualBassReachesSpeakerRenders() async throws {
    var p = SpatialProject.starter()
    p.render.output = .stereo
    p.render.limiter = false
    let plain = try await render(p, seconds: 1)
    p.render.virtualBass = 1.5
    let bassy = try await render(p, seconds: 1)
    #expect(plain.count == bassy.count && plain != bassy)
    p.render.output = .binaural
    let phones = try await render(p, seconds: 1)
    p.render.virtualBass = nil
    #expect(nearlyEqual(try await render(p, seconds: 1), phones))
}

@Test func aManualSeatSteersTheCanceller() async throws {
    var p = SpatialProject.starter()
    p.render.output = .speakers3D
    p.render.limiter = false
    let centred = try await render(p, seconds: 0.5)
    p.render.crosstalkSettings.seatOffsetMetres = 0.15
    let aside = try await render(p, seconds: 0.5)
    #expect(centred.count == aside.count && centred != aside)
    p.render.crosstalkSettings.seatOffsetMetres = 0
    #expect(nearlyEqual(try await render(p, seconds: 0.5), centred))
}

@Test func headWidthReachesTheRender() async throws {
    var p = SpatialProject.starter()
    p.render.output = .binaural
    p.render.limiter = false
    let average = try await render(p, seconds: 0.5)
    p.render.headWidthMetres = 0.17
    let wide = try await render(p, seconds: 0.5)
    #expect(average.count == wide.count && average != wide)
    p.render.headWidthMetres = 0.5  // out of range: the set's own
    #expect(nearlyEqual(try await render(p, seconds: 0.5), average))
}

@Test func auditionSoundsComeFromTheirSide() throws {
    let right = try HRTFAudition.render(set: nil, azimuthDegrees: 30)
    let left = try HRTFAudition.render(set: nil, azimuthDegrees: -30)
    func energy(_ x: [Float], channel: Int) -> Double { stride(from: channel, to: x.count, by: 2).reduce(0) { $0 + Double(x[$1]) * Double(x[$1]) } }
    #expect(energy(right, channel: 1) > 1.5 * energy(right, channel: 0))
    #expect(energy(left, channel: 0) > 1.5 * energy(left, channel: 1))
    let behind = try HRTFAudition.render(set: nil, azimuthDegrees: 150)
    #expect(behind != right && behind.count == right.count)
}

@Test func theControllerSpeakerLaneTradesBassForHarmonics() throws {
    let tone = (0..<Int(rate)).map { Float(0.5 * sin(2 * Double.pi * 120 * Double($0) / rate)) }
    let pad = try HapticRender.controllerSpeaker(tone, sampleRate: rate)
    func at(_ x: [Float], _ hz: Double) -> Double {
        var re = 0.0, im = 0.0
        for n in (x.count / 2)..<x.count { re += Double(x[n]) * cos(2 * .pi * hz * Double(n) / rate); im += Double(x[n]) * sin(2 * .pi * hz * Double(n) / rate) }
        return 4 * (re * re + im * im).squareRoot() / Double(x.count)
    }
    #expect(at(pad, 120) < 0.05 && at(pad, 360) > 0.1)
}

@Test func theRoomFloorAddsATailOnHeadphonesOnly() async throws {
    var p = SpatialProject.starter()
    p.render.output = .binaural
    p.render.limiter = false
    p.render.lateReverb = false
    p.render.earlyReflections = false
    let dry = try await render(p, seconds: 0.6)
    p.render.roomFloorDB = -12
    let floored = try await render(p, seconds: 0.6)
    let energy = { (x: [Float]) in x.reduce(0.0) { $0 + Double($1) * Double($1) } }
    #expect(energy(floored) > energy(dry) * 1.01 && energy(floored) < energy(dry) * 2)
    p.render.output = .stereo
    let stereoFloored = try await render(p, seconds: 0.6)
    p.render.roomFloorDB = nil
    #expect(nearlyEqual(try await render(p, seconds: 0.6), stereoFloored))
}

@Test func matchingYourRoomChangesTheFloorAndDefaultLeavesItAsItWas() async throws {
    var p = SpatialProject.starter()
    p.render.output = .binaural
    p.render.limiter = false
    p.render.lateReverb = false
    p.render.earlyReflections = false
    let dry = try await render(p, seconds: 0.6)
    p.render.roomFloorDB = -20
    let plainFloor = try await render(p, seconds: 0.6)
    p.render.listeningRoom = ListeningRoom(.largeRoom)
    let large = try await render(p, seconds: 0.6)
    #expect(!nearlyEqual(large, plainFloor, tolerance: 1e-3))
    // Head tracking takes the drier DRR, so the tracked render differs too.
    #expect(!nearlyEqual(try await render(p, seconds: 0.6, headTracked: true), large, tolerance: 1e-4))
    p.render.listeningRoom = ListeningRoom(.treatedStudio)
    #expect(!nearlyEqual(try await render(p, seconds: 0.6), large, tolerance: 1e-3))
    // Default is the plain floor exactly; no floor ignores the room; speakers never match one.
    p.render.listeningRoom = nil
    #expect(nearlyEqual(try await render(p, seconds: 0.6), plainFloor))
    p.render.listeningRoom = ListeningRoom(.office)
    p.render.roomFloorDB = nil
    #expect(nearlyEqual(try await render(p, seconds: 0.6), dry))
    p.render.output = .stereo
    p.render.roomFloorDB = -20
    let stereoRoom = try await render(p, seconds: 0.6)
    p.render.listeningRoom = nil
    #expect(nearlyEqual(try await render(p, seconds: 0.6), stereoRoom))
}

@Test func aRoomRecordingIsReadThroughTheLibrary() throws {
    // A synthetic impulse response: a direct impulse, then white noise decaying 60 dB in 0.5 s.
    let rt60 = 0.5
    var ir = [Float](repeating: 0, count: Int(rate * 1.2))
    var seed: UInt64 = 0x9E37_79B9_7F4A_7C15
    ir[200] = 1
    for n in 210..<ir.count {
        seed = seed &* 6364136223846793005 &+ 1442695040888963407
        let white = Double(Int64(bitPattern: seed >> 11) - (1 << 52)) / Double(1 << 52)
        ir[n] = Float(0.08 * white * pow(10, -3 * Double(n - 210) / (rt60 * rate)))
    }
    let fit = try RoomMatch.fit(samples: ir, rate: rate, name: "synthetic")
    #expect(abs(fit.rt60Seconds - rt60) < 0.1 * rt60)
    #expect(fit.drrDB.isFinite && fit.brightness > 0.6 && fit.brightness <= 1.3 && fit.volumeM3 > 0 && fit.name == "synthetic")
    // The fitted room drives the floor like a preset does.
    #expect(RoomMatch.floorParams(ListeningRoom(recording: fit), headTracked: false) != nil)
    #expect(throws: RoomMatch.FitError.self) { try RoomMatch.fit(samples: [Float](repeating: 0, count: 1000), rate: rate, name: "silence") }
}

@Test func headPredictionReachesTheEngine() async throws {
    func predicted(_ on: Bool) async throws -> HeadLatencyReadout {
        var p = SpatialProject.starter()
        p.render.output = .binaural
        p.render.headPredictionEnabled = on
        let instance = try EngineInstance(rate: rate, limiter: false, headTracking: false)
        try instance.apply(try await ProjectCompiler.configuration(project: p, store: store(), sampleRate: rate))
        instance.resetHeadLatency()
        var block = [Float](repeating: 0, count: 2 * 256)
        // A brisk turn, 300 degrees a second, stamped like Core Motion's poses (host ticks) up to now.
        let now = mach_absolute_time()
        for step in 0..<8 {
            let ageMs = Double(7 - step) * 10
            let yaw = Float(step) * 3 * .pi / 180
            let stamp = now - UInt64(ageMs * 1e6 * HostTime.ticksPerNanosecond)
            instance.setHeadOrientation(SIMD4<Float>(0, sin(yaw / 2), 0, cos(yaw / 2)), sensorHostTime: stamp)
        }
        for _ in 0..<4 { instance.renderStereo(&block, frames: 256) }
        return instance.headLatency()
    }
    let on = try await predicted(true), off = try await predicted(false)
    #expect(on.hasData && off.hasData)
    #expect(on.predictionMs > 0 && off.predictionMs == 0)
}

@Test func airPodsOutputRendersThroughApplesMixer() async throws {
    var p = SpatialProject.starter()
    p.render.limiter = false
    p.render.output = .binaural
    let ours = try await render(p, seconds: 0.5)
    p.render.output = .appleSpatial
    let apple = try await render(p, seconds: 0.5)
    #expect(apple.count == ours.count && apple != ours)
    let energy = apple.reduce(0.0) { $0 + Double($1) * Double($1) }
    #expect(energy > 0 && apple.allSatisfy { $0.isFinite })
}

@Test func aSeatedCancellerStillRuns() async throws {
    var p = SpatialProject.starter()
    p.render.output = .speakers3D
    p.render.crosstalkSettings.seatOffsetMetres = 0.2
    let configuration = try await ProjectCompiler.configuration(project: p, store: store(), sampleRate: rate)
    let instance = try EngineInstance(rate: rate, limiter: false)
    try instance.apply(configuration)
    #expect(instance.crosstalkLatencyFrames > 0)
}

@Test func aHeadphoneCorrectionShapesHeadphoneOutputOnly() async throws {
    var p = SpatialProject.starter()
    p.render.output = .binaural
    p.render.limiter = false
    let flat = try await render(p, seconds: 0.5)
    let file = "Preamp: -4 dB\nFilter 1: ON PK Fc 1500 Hz Gain 5 dB Q 1.2\nFilter 2: OFF PK Fc 300 Hz Gain -6 dB Q 1\n"
    #expect(HapticRender.eqFilterCount(file) == 1 && HapticRender.eqFilterCount("nothing") == 0)
    p.render.headphoneEQ = HeadphoneEQ(name: "Test cans", text: file)
    let corrected = try await render(p, seconds: 0.5)
    #expect(flat.count == corrected.count && flat != corrected)
    p.render.headphoneEQ?.enabled = false
    #expect(nearlyEqual(try await render(p, seconds: 0.5), flat))
}

@Test func outputDynamicsChangeTheMixAndOffLeavesItAlone() async throws {
    var p = SpatialProject.starter()
    p.render.output = .binaural
    p.render.limiter = false
    let plain = try await render(p, seconds: 1)
    p.render.processing.dynamics = .night
    let night = try await render(p, seconds: 1)
    #expect(night.count == plain.count && !nearlyEqual(night, plain, tolerance: 1e-3))
    p.render.processing.dynamics = .off
    #expect(p.render.outputProcessing != nil)
    #expect(nearlyEqual(try await render(p, seconds: 1), plain))
    // A target alone turns normalisation on through the same path.
    p.render.processing.loudnessTargetLUFS = -16
    #expect(OutputDSP.dynamicsParams(p.render.processing)?.normalise == 1)
    #expect(OutputDSP.dynamicsParams(OutputProcessing()) == nil)
}

@Test func theLoudnessMeterReadsTheOutput() async throws {
    var p = SpatialProject.starter()
    p.render.limiter = false
    p.render.processing.dynamics = .cinematic
    let configuration = try await ProjectCompiler.configuration(project: p, store: store(), sampleRate: rate)
    let instance = try EngineInstance(rate: rate, limiter: false)
    try instance.apply(configuration)
    try instance.publish(ProjectCompiler.frame(project: p, time: 0))
    try instance.start(from: 0, base: 0)
    var samples = [Float](repeating: 0, count: 2048)
    for block in 0..<60 {
        try instance.publish(ProjectCompiler.frame(project: p, time: Double(block * 1024) / rate))
        try instance.commit()
        instance.renderStereo(&samples, frames: 1024)
    }
    let reading = try #require(instance.meters().loudness)
    #expect(reading.momentaryLUFS.isFinite && reading.momentaryLUFS > -70 && reading.momentaryLUFS < 0)
    #expect(reading.shortTermLUFS.isFinite && reading.integratedLUFS.isFinite)
    #expect(reading.gainReductionDB <= 0)
}

@Test func quietListeningFollowsTheMasterVolume() async throws {
    var p = SpatialProject.starter()
    p.render.output = .binaural
    p.render.limiter = false
    p.render.masterGainDB = -24
    let plain = try await render(p, seconds: 0.6)
    p.render.processing.quietListening = true
    let compensated = try await render(p, seconds: 0.6)
    #expect(!nearlyEqual(compensated, plain, tolerance: 1e-4))
    p.render.processing.quietListening = false
    #expect(nearlyEqual(try await render(p, seconds: 0.6), plain))
    // At the reference level it has nothing to restore.
    p.render.masterGainDB = 0
    let reference = try await render(p, seconds: 0.6)
    p.render.processing.quietListening = true
    #expect(nearlyEqual(try await render(p, seconds: 0.6), reference))
    // The drawn curve: bass up at low volume, 1 kHz untouched, flat at the reference.
    let hz = [40.0, 1000, 8000]
    let quiet = OutputDSP.quietListeningCurve(volumeDB: -30, frequencies: hz)
    #expect(quiet[0] > 3 && abs(quiet[1]) < 1)
    #expect(OutputDSP.quietListeningCurve(volumeDB: 0, frequencies: hz).allSatisfy { abs($0) < 0.1 })
}

/// A stereo clip whose right channel is silent, as a stereo bed in an otherwise empty project.
private func stereoBedProject() async throws -> (SpatialProject, ClipStore) {
    let clips = store()
    let dir = FileManager.default.temporaryDirectory.appendingPathComponent("studio-render-tests-wav-\(UUID().uuidString)")
    try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
    let url = dir.appendingPathComponent("music.wav")
    let writer = try WAVWriter(url: url, format: .float32, sampleRate: 48000, channels: 2)
    var state: UInt32 = 12345
    let frames = 48000
    var interleaved = [Float](repeating: 0, count: frames * 2)
    for n in 0..<frames {
        state = state &* 1664525 &+ 1013904223
        interleaved[2 * n] = (Float(state >> 8) / Float(1 << 24) - 0.5) * 0.4
    }
    try interleaved.withUnsafeBufferPointer { try writer.append($0) }
    _ = try writer.finish()
    let ref = try await clips.importFile(url)
    var p = SpatialProject.starter()
    p.sources = []
    p.render.output = .binaural
    p.render.limiter = false
    p.render.lateReverb = false
    p.render.earlyReflections = false
    p.clips.append(ref)
    p.beds.append(AmbisonicBed(name: "Music", clip: ref.id))
    return (p, clips)
}

private func channelEnergy(_ stereo: [Float], _ channel: Int) -> Double {
    stride(from: channel, to: stereo.count, by: 2).reduce(0.0) { $0 + Double(stereo[$1]) * Double(stereo[$1]) }
}

@Test func aStereoBedPlaysAsIsAndTheVirtualizerPutsItOnSpeakers() async throws {
    var (p, clips) = try await stereoBedProject()
    let plain = try await render(p, seconds: 0.5, store: clips)
    // Hard left stays hard left: the bed is played as it is, not spatialised.
    #expect(channelEnergy(plain, 0) > 1 && channelEnergy(plain, 1) < 1e-9)
    p.render.processing.virtualizer = true
    let virtualized = try await render(p, seconds: 0.5, store: clips)
    // The left speaker now reaches the right ear too.
    #expect(channelEnergy(virtualized, 1) > 1e-3 * channelEnergy(virtualized, 0))
    p.render.processing.virtualizer = false
    #expect(nearlyEqual(try await render(p, seconds: 0.5, store: clips), plain))
    // Headphones only: on speakers the setting does nothing.
    p.render.output = .stereo
    let speakers = try await render(p, seconds: 0.5, store: clips)
    p.render.processing.virtualizer = true
    #expect(nearlyEqual(try await render(p, seconds: 0.5, store: clips), speakers))
}

@Test func sourceWidthSpreadsTheSourceAndAPointIsUnchanged() async throws {
    var p = SpatialProject.starter()
    p.render.output = .binaural
    p.render.limiter = false
    let point = try await render(p, seconds: 0.5)
    p.sources[0].width = 120
    let wide = try await render(p, seconds: 0.5)
    #expect(!nearlyEqual(wide, point, tolerance: 1e-4))
    p.sources[0].width = 0
    #expect(p.sources[0].widthDegrees == 0)
    #expect(nearlyEqual(try await render(p, seconds: 0.5), point))
}

/// A stereo clip with different noise in each channel, as the only thing in a project, and the clip's own samples.
private func stereoMusicProject() async throws -> (SpatialProject, ClipStore, [Float]) {
    let clips = store()
    let dir = FileManager.default.temporaryDirectory.appendingPathComponent("studio-render-tests-wav-\(UUID().uuidString)")
    try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
    let url = dir.appendingPathComponent("music.wav")
    let writer = try WAVWriter(url: url, format: .float32, sampleRate: 48000, channels: 2)
    var state: UInt32 = 777
    var interleaved = [Float](repeating: 0, count: 48000 * 2)
    for i in interleaved.indices {
        state = state &* 1664525 &+ 1013904223
        interleaved[i] = (Float(state >> 8) / Float(1 << 24) - 0.5) * (i % 2 == 0 ? 0.4 : 0.2)
    }
    try interleaved.withUnsafeBufferPointer { try writer.append($0) }
    _ = try writer.finish()
    let ref = try await clips.importFile(url)
    var p = SpatialProject.starter()
    p.sources = []
    p.render.limiter = false
    p.render.lateReverb = false
    p.render.earlyReflections = false
    p.clips.append(ref)
    p.beds.append(AmbisonicBed(name: "Music", clip: ref.id))
    return (p, clips, interleaved)
}

@Test func theReferenceBypassesEveryOutputStage() async throws {
    var (p, clips, music) = try await stereoMusicProject()
    // Every stage on, on headphones and on 3D speakers.
    p.render.masterGainDB = -6
    p.render.roomFloorDB = -18
    p.render.virtualBass = 1.5
    p.render.headphoneEQ = HeadphoneEQ(name: "Phones", text: "Preamp: -4 dB\nFilter 1: ON PK Fc 3000 Hz Gain 6 dB Q 1.4")
    p.render.processing.dynamics = .night
    p.render.processing.loudnessTargetLUFS = -14
    p.render.processing.quietListening = true
    p.render.processing.virtualizer = true
    let frames = 24000
    // The plain stereo downmix of what is in the scene: the clip as it is, at the master volume plus the match gain.
    let match = 2.5
    let gain = Float(pow(10, (p.render.masterGainDB + match) / 20))
    let plain = music[0..<(frames * 2)].map { $0 * gain }
    for output in [OutputMode.binaural, .speakers3D, .stereo] {
        p.render.output = output
        let processed = try await render(p, seconds: 0.5, store: clips)
        #expect(!nearlyEqual(processed, plain, tolerance: 1e-3))
        var reference = p
        reference.render = p.render.referenceStereo(matchGainDB: match)
        #expect(nearlyEqual(try await render(reference, seconds: 0.5, store: clips), plain))
    }
}

@Test func levelMatchingUsesTheEnginesMeterOnBothSides() async throws {
    var (p, clips, _) = try await stereoMusicProject()
    p.render.output = .binaural
    p.render.processing.loudnessTargetLUFS = -14
    p.render.processing.dynamics = .smallSpeakers
    let snapshot = p
    let request = RenderRequest(startSeconds: 0, durationSeconds: 1, blockFrames: 1024,
                                frame: { ProjectCompiler.frame(project: snapshot, time: $0) }, strikes: [])
    var reference = p
    reference.render = p.render.referenceStereo()
    let a = try await ProjectCompiler.configuration(project: p, store: clips, sampleRate: rate)
    let b = try await ProjectCompiler.configuration(project: reference, store: clips, sampleRate: rate)
    let processed = try OfflineRender.measureLoudness(a, request)
    let plain = try OfflineRender.measureLoudness(b, request)
    #expect(processed.isFinite && plain.isFinite && processed > -40 && plain > -40)
    let gain = LevelMatch.referenceGainDB(processedLUFS: processed, referenceLUFS: plain)
    // Played with the match gain, the reference measures as loud as the processed side.
    reference.render = p.render.referenceStereo(matchGainDB: gain)
    let matched = try OfflineRender.measureLoudness(try await ProjectCompiler.configuration(project: reference, store: clips, sampleRate: rate), request)
    #expect(abs(matched - processed) < 0.1)
}

/// Equal to within float rounding: some library state (an HRTF set's caches) carries between engines in one process, which moves
/// a render by about one rounding step after a different setting was used. Real changes are thousands of times larger.
private func nearlyEqual(_ a: [Float], _ b: [Float], tolerance: Float = 1e-5) -> Bool {
    guard a.count == b.count else { return false }
    for i in a.indices where abs(a[i] - b[i]) > tolerance { return false }
    return true
}

// MARK: HRTF catalogue and the tournament's sounds

@Test func aCatalogueOfSphereHeadsRanksAndShortlistsBySize() throws {
    let ids = [0.075, 0.08, 0.0875, 0.095, 0.10].map(HRTFSphereVariant.id(radius:))
    let catalogue = try HRTFCatalogueIndex.empty()
    for id in ids { try catalogue.add(id: id) }
    #expect(catalogue.count == 5)
    let widths = catalogue.entries.map(\.headWidthMetres)
    #expect(widths == widths.sorted() && !catalogue.entries[0].widthIsMeasured)
    // A 16.5 cm head is the 9.5 cm sphere on the fitting scale.
    let ranked = catalogue.rank(.init(headWidthMetres: 0.165))
    #expect(ranked.first?.id == HRTFSphereVariant.id(radius: 0.095) && ranked.allSatisfy { $0.distance != nil })
    let field = catalogue.shortlist(.init(headWidthMetres: 0.165), count: 3)
    #expect(field.count == 3 && field.first == HRTFSphereVariant.id(radius: 0.095) && field.contains(HRTFSphereVariant.id(radius: 0.075)))
    #expect((catalogue.distance(ids[2], ids[3]) ?? 99) < (catalogue.distance(ids[2], ids[4]) ?? 0))
    #expect(catalogue.distance(ids[0], "nobody") == nil)
    // Measured sizes win over the estimate.
    try catalogue.add(id: "sphere", sizes: .init(headWidthMetres: 0.15, headDepthMetres: 0.19, pinnaHeightMetres: 0.064))
    #expect(catalogue.entry("sphere")?.widthIsMeasured == true && catalogue.entry("sphere")?.headWidthMetres == Double(Float(0.15)))
    #expect(catalogue.rank(.init(headWidthMetres: 0.15, headDepthMetres: 0.19, pinnaHeightMetres: 0.064)).first?.id == "sphere")
    // The file round-trips.
    let url = FileManager.default.temporaryDirectory.appendingPathComponent("studio-catalogue-\(UUID().uuidString).mshcat")
    defer { try? FileManager.default.removeItem(at: url) }
    try catalogue.save(url)
    #expect(try HRTFCatalogueIndex.load(url).entries == catalogue.entries)
    #expect(throws: LibraryError.self) { try catalogue.add(id: "not-a-pack.mshrtf") }
}

@Test func theTournamentsSoundsFollowTheirPlaceAndHead() throws {
    func burst(_ id: String, _ az: Double, _ el: Double) throws -> [Float] {
        try HRTFAudition.render(set: id, azimuthDegrees: az, elevationDegrees: el)
    }
    let above = try burst("sphere", 30, 35), below = try burst("sphere", 30, -25), level = try burst("sphere", 30, 0)
    #expect(above.count == level.count && above != below && above != level)
    #expect(try burst("sphere", 30, 0) == level)  // the elevation default keeps the old horizontal-plane sound
    #expect(try burst(HRTFSphereVariant.id(radius: 0.08), 30, 0) != level)
    // Right of centre is louder in the right ear for every place the tournament uses.
    for (az, el) in [(30.0, 35.0), (150.0, -25.0)] {
        let s = try burst("sphere", az, el)
        var l = 0.0, r = 0.0
        for n in stride(from: 0, to: s.count, by: 2) { l += Double(s[n] * s[n]); r += Double(s[n + 1] * s[n + 1]) }
        #expect(r > l)
    }
}

@Test func experimentalRoomSettingsRenderAndSurviveProjectRoundTrip() async throws {
    var p = room()
    let reference = try await render(p, seconds: 0.45)
    p.render.octaveReflections = true
    p.render.fullBandAir = true
    p.render.fineRoomTail = true
    p.render.convolutionHRTF = true
    let decoded = try JSONDecoder().decode(SpatialProject.self, from: JSONEncoder().encode(p))
    #expect(decoded.render == p.render)
    let upgraded = try await render(decoded, seconds: 0.45)
    #expect(upgraded.count == reference.count)
    #expect(upgraded.allSatisfy { $0.isFinite })
    #expect(zip(upgraded, reference).contains { abs($0 - $1) > 1e-5 })
}

@Test func studioAndDirectCOutputAreBitIdentical() async throws {
    var p = room()
    p.sources = []
    p.render.masterGainDB = -18
    p.render.processing.quietListening = true
    p.render.processing.dynamics = .night
    let instance = try EngineInstance(rate: rate, limiter: false)
    try instance.apply(try await ProjectCompiler.configuration(project: p, store: store(), sampleRate: rate))
    var d = ms_engine_desc()
    ms_engine_desc_default(&d)
    d.block_frames = 256
    d.limiter = 0
    var c: OpaquePointer?
    try #require(ms_engine_create(&d, &c) == MS_OK)
    defer { ms_engine_destroy(c) }
    try #require(ms_engine_set_output_target(c, MS_PROFILE_HEADPHONES) == MS_OK)
    var quiet = ms_loudness_comp_params()
    ms_loudness_comp_params_default(&quiet)
    quiet.listening_phon = ms_loudness_comp_phon_for_volume(83, -18)
    try #require(ms_engine_set_loudness_comp(c, &quiet) == MS_OK)
    var night = ms_dynamics_params()
    try #require(ms_dynamics_params_preset(MS_DYNAMICS_NIGHT, &night) == MS_OK)
    try #require(ms_engine_set_dynamics(c, &night) == MS_OK)
    // Inject exactly the same non-silent signal at the output-chain boundary on both engines.
    let stimulus: ms_bus_processor = { _, l, r, n, frame in
        for i in 0..<Int(n) {
            let x: Float = (frame + UInt64(i)) % 1901 < 13 ? 0.3 : 0
            l?[i] = x
            r?[i] = x * 0.5
        }
    }
    for engine in [instance.engine, try #require(c)] {
        try #require(ms_bus_set_processor(engine, 1, stimulus, nil) == MS_OK)
        try #require(ms_engine_commit(engine) == MS_OK)
    }
    var studio = [Float](repeating: 0, count: 32768)
    var direct = studio
    instance.renderStereo(&studio, frames: studio.count / 2)
    ms_engine_render_interleaved(c, &direct, 16384)
    #expect(studio.contains { $0 != 0 })
    #expect(studio.elementsEqual(direct, by: { $0.bitPattern == $1.bitPattern }))
}
