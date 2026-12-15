import Foundation
import StudioKit
import Testing

@Test func levelMatchGainIsTheLoudnessGapClampedAndZeroForSilence() {
    #expect(abs(LevelMatch.referenceGainDB(processedLUFS: -18, referenceLUFS: -22.5) - 4.5) < 1e-12)
    #expect(abs(LevelMatch.referenceGainDB(processedLUFS: -26, referenceLUFS: -20) + 6) < 1e-12)
    #expect(LevelMatch.referenceGainDB(processedLUFS: -10, referenceLUFS: -60) == LevelMatch.maximumGainDB)
    #expect(LevelMatch.referenceGainDB(processedLUFS: -65, referenceLUFS: -5) == -LevelMatch.maximumGainDB)
    #expect(LevelMatch.referenceGainDB(processedLUFS: nil, referenceLUFS: -20) == 0)
    #expect(LevelMatch.referenceGainDB(processedLUFS: -20, referenceLUFS: -.infinity) == 0)
    #expect(LevelMatch.referenceGainDB(processedLUFS: -80, referenceLUFS: -20) == 0)
    #expect(LevelMatch.referenceGainDB(processedLUFS: .nan, referenceLUFS: -20) == 0)
}

@Test func aCrossfadeDipsSwapsOnceAndCompletes() {
    var x = ABCrossfade(side: .processed, fadeSeconds: 0.024)
    #expect(x.trim == 1 && !x.isSwitching)
    let began = x.request(.reference)
    #expect(began)
    #expect(x.live == .processed && x.target == .reference)
    var trims: [Double] = []
    var swaps = 0
    for _ in 0..<200 {
        if x.advance(by: 0.001) {
            swaps += 1
            #expect(x.trim == 0 && x.live == .processed)
            // Nothing moves while the engine swaps.
            let moved = x.advance(by: 0.5)
            #expect(!moved && x.phase == .swapping)
            x.swapFinished(to: x.target)
        }
        trims.append(x.trim)
        if !x.isSwitching { break }
    }
    #expect(swaps == 1)
    #expect(!x.isSwitching && x.live == .reference && x.trim == 1)
    // Down to silence, then back up, with no jump bigger than a few percent per millisecond.
    let lowest = trims.firstIndex(of: 0)!
    #expect(zip(trims[..<lowest], trims[1...lowest]).allSatisfy { $1 <= $0 })
    #expect(zip(trims[lowest...].dropLast(), trims[(lowest + 1)...]).allSatisfy { $1 >= $0 })
    #expect(zip(trims.dropLast(), trims.dropFirst()).allSatisfy { abs($1 - $0) < 0.07 })
    // Asking for the live side does nothing.
    let again = x.request(.reference)
    #expect(!again)
}

@Test func aCrossfadeTurnsRoundMidFadeAndSetJumpsWhenStopped() {
    var x = ABCrossfade(side: .processed, fadeSeconds: 0.02)
    x.toggle()
    while !x.advance(by: 0.005) {}
    x.swapFinished(to: .reference)
    _ = x.advance(by: 0.015)
    let level = x.trim
    #expect(level > 0.5 && level < 1)
    // Back to processed mid fade-in: it fades out from the same level.
    let turned = x.request(.processed)
    #expect(turned)
    #expect(abs(x.trim - level) < 1e-9)
    while !x.advance(by: 0.005) {}
    x.swapFinished(to: .processed)
    while x.isSwitching { _ = x.advance(by: 0.005) }
    #expect(x.live == .processed)
    x.set(.reference)
    #expect(x.live == .reference && x.target == .reference && x.trim == 1 && !x.isSwitching)
}

@Test func theReferenceTurnsEveryOutputStageOffAndKeepsTheScene() {
    var r = RenderSettings()
    r.output = .speakers3D
    r.masterGainDB = -12
    r.roomFloorDB = -20
    r.virtualBass = 1.5
    r.headphoneEQ = HeadphoneEQ(name: "Phones", text: "Preamp: -3 dB")
    r.processing.dynamics = .night
    r.processing.loudnessTargetLUFS = -16
    r.processing.quietListening = true
    r.processing.virtualizer = true
    r.reverbTrimDB = -3
    let ref = r.referenceStereo(matchGainDB: 4)
    #expect(ref.output == .stereo)
    #expect(ref.headphoneEQ == nil && ref.roomFloorDB == nil && ref.virtualBass == nil)
    #expect(ref.processing.isNeutral)
    #expect(ref.masterGainDB == -8)
    #expect(ref.limiter == r.limiter && ref.reverbTrimDB == r.reverbTrimDB && ref.lateReverb == r.lateReverb)
    // Every processing stage of the reference's own chain is dark.
    let lit = SignalChain.stages(for: ref, sourceCount: 1).filter(\.isOn).map(\.kind)
    #expect(lit == [.sources, .spatial, .limiter, .device])
    #expect(!RenderSettings.appleSpatialSettings.supportsReference)
    #expect(RenderSettings().supportsReference)
}

@Test func theChainStripFollowsTheSettings() {
    var r = RenderSettings()
    r.output = .binaural
    r.limiter = false
    func kinds(_ r: RenderSettings) -> [ChainStage.Kind] { SignalChain.stages(for: r, sourceCount: 2).map(\.kind) }
    func on(_ r: RenderSettings) -> Set<ChainStage.Kind> { Set(SignalChain.stages(for: r, sourceCount: 2).filter(\.isOn).map(\.kind)) }
    #expect(kinds(r) == [.sources, .spatial, .virtualizer, .roomFloor, .headphoneEQ, .quietListening, .dynamics, .limiter, .device])
    #expect(on(r) == [.sources, .spatial, .device])
    #expect(SignalChain.stages(for: r, sourceCount: 2)[1].title == "HRTF")

    r.processing.virtualizer = true
    r.roomFloorDB = -20
    r.processing.quietListening = true
    r.headphoneEQ = HeadphoneEQ(name: "Phones", text: "Preamp: -3 dB")
    r.processing.loudnessTargetLUFS = -14
    r.limiter = true
    #expect(on(r) == Set(kinds(r)))
    r.headphoneEQ?.enabled = false
    r.roomFloorDB = -40
    #expect(!on(r).contains(.headphoneEQ) && !on(r).contains(.roomFloor))

    r.output = .speakers3D
    #expect(kinds(r) == [.sources, .spatial, .virtualBass, .speakerCorrection, .quietListening, .dynamics, .limiter, .device])
    #expect(SignalChain.stages(for: r, sourceCount: 2)[1].title == "HRTF + Canceller")
    #expect(!on(r).contains(.virtualBass))
    r.virtualBass = 1
    #expect(on(r).contains(.virtualBass))
    r.selectSpeakerProfile(.externalSub)
    #expect(!kinds(r).contains(.crossover))
    r.selectSpeakerProfile(.discreteSub)
    #expect(kinds(r) == [.sources, .spatial, .virtualBass, .crossover, .speakerCorrection, .quietListening, .dynamics, .limiter, .device])

    r.output = .appleSpatial
    #expect(kinds(r) == [.sources, .spatial, .roomFloor, .quietListening, .dynamics, .limiter, .device])
    #expect(!SignalChain.stages(for: RenderSettings(), sourceCount: 0)[0].isOn)
    #expect(SignalChain.stages(for: r, sourceCount: 2).allSatisfy { !$0.explanation.isEmpty })
}

private extension RenderSettings {
    static var appleSpatialSettings: RenderSettings {
        var r = RenderSettings()
        r.output = .appleSpatial
        return r
    }
}
