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

private func render(_ project: SpatialProject, seconds: Double) async throws -> [Float] {
    let configuration = try await ProjectCompiler.configuration(project: project, store: store(), sampleRate: rate)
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
    let take = try HapticRender.convert(stereo: bursts(left: 1, right: 1), sampleRate: rate, settings: HapticSettings())
    #expect(take.left.count == Int(rate) && take.right == take.left)
    #expect(take.onsets == 5)
    #expect(take.peak > 0.2 && take.peak <= 0.95)
    #expect(abs(take.balance) < 1e-9)
}

@Test func aSoundToTheRightLeansIntoTheRightHand() throws {
    var settings = HapticSettings()
    let leaning = try HapticRender.convert(stereo: bursts(left: 0.2, right: 1), sampleRate: rate, settings: settings)
    #expect(leaning.balance > 0.5)
    settings.spread = 0
    #expect(abs(try HapticRender.convert(stereo: bursts(left: 0.2, right: 1), sampleRate: rate, settings: settings).balance) < 1e-6)
}

@Test func hapticSettingsReachTheConverter() throws {
    var settings = HapticSettings()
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
    let take = try HapticRender.convert(stereo: stereo, sampleRate: rate, settings: HapticSettings())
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
    #expect(try await render(p, seconds: 1) == phones)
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
    #expect(try await render(p, seconds: 0.5) == centred)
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
    #expect(try await render(p, seconds: 0.5) == average)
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
    #expect(try await render(p, seconds: 0.6) == stereoFloored)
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
