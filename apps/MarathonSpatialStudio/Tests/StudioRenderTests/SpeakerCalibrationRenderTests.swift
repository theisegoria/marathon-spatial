import Foundation
import StudioKit
import StudioRender
import Testing

// Speaker calibration and the Advanced engine choices, through the library, into memory. No device is opened: the "room" is a
// delay and a gain applied to the library's own test signal.

private let rate = 48000.0

/// What a microphone at the seat records: each speaker's channel delayed and scaled, summed, with a little noise, preceded by a
/// short silence (the recording starts before playback).
private func simulatedRoom(_ signal: [Float], channels: Int, delays: [Double], gains: [Float], frames: Int, seed: UInt64) -> [Float] {
    var out = [Float](repeating: 0, count: frames)
    let lead = 2400
    for c in 0..<channels {
        let d = lead + Int((delays[c] * rate).rounded())
        for f in 0..<(signal.count / channels) where f + d < frames { out[f + d] += gains[c] * signal[f * channels + c] }
    }
    var state = seed
    for i in out.indices {
        state = state &* 6364136223846793005 &+ 1442695040888963407
        out[i] += (Float(state >> 40) / Float(1 << 24) - 0.5) * 2e-4
    }
    return out
}

@Test func aCalibrationFindsEachSpeakersDelayAndLevel() throws {
    let cal = try SpeakerCalibrator(sampleRate: rate, channels: 2)
    #expect(cal.recordingFrames >= cal.signal.count / 2)
    // The left speaker is 1 ms nearer and 6 dB louder than the right.
    for (i, jitter) in [0.0, 0.00002, -0.00002].enumerated() {
        let take = try cal.add(recording: simulatedRoom(cal.signal, channels: 2, delays: [0.002 + jitter, 0.003 + jitter], gains: [0.5, 0.25],
                                                        frames: cal.recordingFrames, seed: UInt64(i + 1)))
        #expect(take.confidence >= 3)
        #expect(take.snrDB.count == 2)
    }
    #expect(cal.recordingCount == 3)
    let result = try cal.analyse(target: .flat)
    #expect(result.channels == 2 && result.speakers.count == 2 && result.recordings == 3)
    #expect(result.gridHz.count == 121 && result.measuredDB.count == 2 && result.correctedDB[0].count == 121)
    // The nearer, louder left speaker waits for the right and comes down to its level.
    #expect(abs(result.speakers[0].delaySeconds - 0.001) < 0.0002, "\(result.speakers.map(\.delaySeconds))")
    #expect(result.speakers[1].delaySeconds < 0.0002)
    #expect(result.speakers[0].trimDB < result.speakers[1].trimDB - 4, "\(result.speakers.map(\.trimDB))")
    #expect(result.plantDB.count == 2)
    // The document keeps it, and an older reader's missing fields default.
    var render = RenderSettings()
    render.output = .stereo
    render.speakerCalibration = result
    let back = try JSONDecoder().decode(RenderSettings.self, from: JSONEncoder().encode(render))
    #expect(back.speakerCalibration == result)
    cal.removeLast()
    #expect(cal.recordingCount == 2)
}

@Test func aSpeakerCalibrationReachesSpeakerRendersOnly() async throws {
    var p = SpatialProject.starter()
    p.render.output = .stereo
    p.render.limiter = false
    p.render.earlyReflections = false
    func render(_ project: SpatialProject) async throws -> [Float] {
        let configuration = try await ProjectCompiler.configuration(project: project, store: ClipStore(directory: FileManager.default.temporaryDirectory
            .appendingPathComponent("studio-cal-tests-\(UUID().uuidString)")), sampleRate: rate)
        let snapshot = project
        let request = RenderRequest(startSeconds: 0, durationSeconds: 0.5, blockFrames: 1024, frame: { ProjectCompiler.frame(project: snapshot, time: $0) },
                                    strikes: [])
        var out: [Float] = []
        try OfflineRender.run(configuration, request) { out += $0.samples }
        return out
    }
    func channelEnergy(_ s: [Float], _ c: Int) -> Double { stride(from: c, to: s.count, by: 2).reduce(0.0) { $0 + Double(s[$1]) * Double(s[$1]) } }
    let plain = try await render(p)
    var cal = SpeakerCalibration()
    cal.speakers = [SpeakerChannelCorrection(trimDB: -6), SpeakerChannelCorrection()]
    p.render.speakerCalibration = cal
    let trimmed = try await render(p)
    let before = channelEnergy(plain, 0) / channelEnergy(plain, 1), after = channelEnergy(trimmed, 0) / channelEnergy(trimmed, 1)
    // -6 dB on the left is a quarter of its energy.
    #expect(abs(after / before - 0.251) < 0.03, "ratio \(after / before)")
    // Switched off, or on headphones, it is as if never measured.
    p.render.speakerCalibration?.enabled = false
    #expect(try await render(p) == plain)
    p.render.speakerCalibration?.enabled = true
    p.render.output = .binaural
    let phones = try await render(p)
    p.render.speakerCalibration = nil
    #expect(try await render(p) == phones)
}

@Test func everyDecoderAndOrderBuildsAnEngine() throws {
    for decoder in BinauralDecoderChoice.allCases {
        for order in [1, 3, 7] {
            var advanced = AdvancedRenderSettings()
            advanced.decoder = decoder
            advanced.ambisonicOrder = order
            let instance = try EngineInstance(rate: rate, limiter: false, headTracking: false, advanced: advanced)
            #expect(instance.advanced == advanced)
        }
    }
}

@Test func aDecoderChangeNeedsANewEngine() async throws {
    var p = SpatialProject.starter()
    let instance = try EngineInstance(rate: rate, limiter: true, headTracking: false)
    let same = try await ProjectCompiler.configuration(project: p, store: ClipStore(directory: FileManager.default.temporaryDirectory
        .appendingPathComponent("studio-dec-tests-\(UUID().uuidString)")), sampleRate: rate)
    #expect(instance.canApply(same))
    p.render.advancedSettings.decoder = .leastSquares
    var changed = same
    changed.render = p.render
    #expect(!instance.canApply(changed))
    // The default written back is no field at all, so older readers see nothing new.
    p.render.advancedSettings = AdvancedRenderSettings()
    #expect(p.render.advanced == nil)
}

// MARK: Bass handoff

/// Low (50 Hz) and high (400 Hz) content, the same in both ears.
private func lowAndHigh(seconds: Double = 1) -> [Float] {
    (0..<Int(seconds * rate)).flatMap { i -> [Float] in
        let t = Double(i) / rate
        let x = Float(0.4 * sin(2 * .pi * 50 * t) + 0.2 * sin(2 * .pi * 400 * t))
        return [x, x]
    }
}

@Test func theBassHandoffFollowsTheOutput() throws {
    var settings = HapticFeelSettings()
    settings.bassHandoff = BassHandoff()
    var phones = RenderSettings()
    phones.output = .binaural
    var laptop = RenderSettings()
    laptop.output = .stereo
    var sub = laptop
    var cal = SpeakerCalibration()
    cal.channels = 3
    cal.speakers = [SpeakerChannelCorrection(), SpeakerChannelCorrection(), SpeakerChannelCorrection()]
    sub.speakerCalibration = cal

    let h = BassHandoff()
    let onPhones = try HapticRender.bassSplit(h, render: phones)
    let onLaptop = try HapticRender.bassSplit(h, render: laptop)
    let withSub = try HapticRender.bassSplit(h, render: sub)
    #expect(onPhones.cutoffSource == .none && onPhones.lowGain == 1)
    #expect(onLaptop.cutoffSource == .assumed && abs(onLaptop.speakerCutoffHz - 160) < 1)
    #expect(withSub.cutoffSource == .subwoofer && withSub.lowGain < onLaptop.lowGain && withSub.lowGain >= 0.3 - 1e-6)
    // Measured speakers win over the assumption.
    var measured = laptop
    var flat = SpeakerCalibration()
    flat.speakers = [SpeakerChannelCorrection(), SpeakerChannelCorrection()]
    flat.lowCutoffHz = 70
    measured.speakerCalibration = flat
    let reach = try HapticRender.bassSplit(h, render: measured)
    #expect(reach.cutoffSource == .measured && abs(reach.speakerCutoffHz - 70) < 1 && reach.lowGain < onLaptop.lowGain)

    // A take of a 30 Hz rumble and a 300 Hz buzz: the subwoofer's split keeps the buzz and takes most of the rumble away.
    let n = Int(rate)
    let rumble = (0..<n).map { Float(0.4 * sin(2 * .pi * 30 * Double($0) / rate)) }
    let buzz = (0..<n).map { Float(0.2 * sin(2 * .pi * 300 * Double($0) / rate)) }
    func take(_ x: [Float]) -> HapticTake { HapticTake(sampleRate: rate, sound: x, left: x, right: x, onsets: 0) }
    func energy(_ x: [Float]) -> Double { x.dropFirst(n / 4).reduce(0) { $0 + Double($1) * Double($1) } }
    let lowKept = energy(try HapticRender.applyBassSplit(withSub, to: take(rumble)).left) / energy(rumble)
    let highKept = energy(try HapticRender.applyBassSplit(withSub, to: take(buzz)).left) / energy(buzz)
    #expect(abs(lowKept - withSub.lowGain * withSub.lowGain) < 0.1, "low band kept \(lowKept), gain \(withSub.lowGain)")
    #expect(abs(highKept - 1) < 0.1, "high band kept \(highKept)")
    // On headphones the grips keep the whole felt band.
    #expect(abs(energy(try HapticRender.applyBassSplit(onPhones, to: take(rumble)).left) / energy(rumble) - 1) < 0.1)
    // The project path: on, the output changes the take; off, it is the converter's own.
    let stereo = lowAndHigh()
    let tPhones = try HapticRender.convert(stereo: stereo, sampleRate: rate, settings: settings, render: phones)
    let tSub = try HapticRender.convert(stereo: stereo, sampleRate: rate, settings: settings, render: sub)
    #expect(tPhones.left != tSub.left)
    // Off, the converter's own take, whatever the output.
    settings.bassHandoff = nil
    let plain = try HapticRender.convert(stereo: stereo, sampleRate: rate, settings: settings)
    #expect(try HapticRender.convert(stereo: stereo, sampleRate: rate, settings: settings, render: sub) == plain)
}

@Test func hapticSettingsFromBeforeTheHandoffStillOpen() throws {
    let old = #"{"character":"weapon","strength":1.2,"lowEnd":1,"buzz":1,"hits":1,"spread":1.6}"#
    let s = try JSONDecoder().decode(HapticFeelSettings.self, from: Data(old.utf8))
    #expect(s.bassHandoff == nil && s.character == .weapon)
    var on = s
    on.bassHandoff = BassHandoff()
    on.bassHandoff?.subLowGain = 0.5
    #expect(try JSONDecoder().decode(HapticFeelSettings.self, from: JSONEncoder().encode(on)) == on)
    #expect(try JSONDecoder().decode(BassHandoff.self, from: Data(#"{"highGain":1.5}"#.utf8)).subLowGain == 0.3)
}
