import Foundation
import Testing

import MarathonSpatial
import MarathonSpatialHRTFData

// These render into memory. SpatialOutput is never created here.
@Suite struct OfflineRender {
    @Test func aSourceToTheRightIsLouderInTheRightEar() throws {
        let url = try #require(HRTFData.url(forSet: "sadie2_d1_ku100"))
        let engine = try SpatialEngine(.init(limiter: false))
        let set = try HRTF(contentsOf: url, sampleRate: engine.sampleRate)
        #expect(set.info.directions == 8802)
        try engine.setHRTF(set)

        let tone = (0..<4800).map { 0.5 * sin(Float($0) * 2 * .pi * 3000 / 48000) }
        let buffer = try engine.makeBuffer(interleaved: tone, channels: 1, sampleRate: 48000)
        let source = try engine.makeSource()
        var parameters = SpatialEngine.defaultSourceParameters
        parameters.position = .init(x: 1, y: 0, z: 0)
        try engine.set(source, parameters: parameters)
        try engine.attach(buffer, to: source)
        try engine.play(source)
        try engine.commit()

        let stereo = engine.renderInterleaved(frames: 4800)
        var left: Float = 0, right: Float = 0
        for i in stride(from: 0, to: stereo.count, by: 2) {
            left += stereo[i] * stereo[i]
            right += stereo[i + 1] * stereo[i + 1]
        }
        #expect(right > 4 * left)
        #expect(engine.stats.faults == 0)
    }
}

@Test func eightBandReflectionsArriveFromTheirDirection() throws {
    let url = try #require(HRTFData.url(forSet: "sadie2_d1_ku100"))
    func render(_ taps: [OctaveReflectionTap]) throws -> [Float] {
        let engine = try SpatialEngine(.init(limiter: false))
        try engine.setHRTF(try HRTF(contentsOf: url, sampleRate: engine.sampleRate))
        let tone = (0..<4800).map { 0.5 * sin(Float($0) * 2 * .pi * 3000 / 48000) }
        let buffer = try engine.makeBuffer(interleaved: tone, channels: 1, sampleRate: 48000)
        let source = try engine.makeSource()
        var parameters = SpatialEngine.defaultSourceParameters
        parameters.position = .init(x: 0, y: 0, z: -2)
        try engine.set(source, parameters: parameters)
        try engine.attach(buffer, to: source)
        try engine.setReflections(taps, for: source)
        try engine.play(source)
        try engine.commit()
        let stereo = engine.renderInterleaved(frames: 9600)
        #expect(engine.stats.faults == 0)
        return stereo
    }
    var tap = OctaveReflectionTap()
    tap.delay_seconds = 0.03
    tap.direction = .init(x: 1, y: 0, z: 0)
    tap.gain = (0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5)
    let dry = try render([]), wet = try render([tap])
    // The tone ends at frame 4800 and its direct sound soon after; its reflection, 30 ms behind, is still arriving, from the right.
    var left: Float = 0, right: Float = 0, rest: Float = 0
    for frame in 5300..<6100 {
        left += wet[2 * frame] * wet[2 * frame]
        right += wet[2 * frame + 1] * wet[2 * frame + 1]
        rest += dry[2 * frame] * dry[2 * frame] + dry[2 * frame + 1] * dry[2 * frame + 1]
    }
    #expect(right > 2 * left)
    #expect(left + right > 100 * rest)
}

@Test func outputProfilesAndOptionalDSPStayOffline() throws {
    let engine = try SpatialEngine()
    let bus = try engine.makeBus()
    for profile in OutputProfile.allCases {
        try engine.apply(profile)
        try engine.setQuietListening(volumeDB: -20)
        try engine.setHeadPrediction(enabled: false)
        if profile == .headphones {
            try engine.setVirtualizer(on: bus)
        } else {
            #expect(throws: SpatialError.self) { try engine.setVirtualizer(on: bus) }
        }
        try engine.commit()
        #expect(engine.renderInterleaved(frames: 513).allSatisfy { $0 == 0 })
    }
}
