import Foundation
import Testing
@testable import StudioKit

@Suite struct ListeningSetupTests {
    @Test func stepsFollowTheDevice() {
        #expect(ListeningSetup(device: .headphones).steps == [.device, .headWidth, .extras, .summary])
        #expect(ListeningSetup(device: .speakers3D).steps == [.device, .headWidth, .extras, .summary])
        #expect(ListeningSetup(device: .speakers).steps == [.device, .summary])
        #expect(ListeningSetup(device: .airPods).steps == [.device, .summary])
    }

    @Test func eachDeviceWritesItsOutput() {
        for device in ListeningDevice.allCases {
            var render = RenderSettings()
            ListeningSetup(device: device).apply(to: &render)
            #expect(render.output == device.output)
            #expect(ListeningDevice(output: device.output) == device)
        }
    }

    @Test func threeDSpeakerPlacementSetsSpanAndDistance() {
        var render = RenderSettings()
        ListeningSetup(device: .speakers3D, placement: .laptop).apply(to: &render)
        #expect(render.crosstalkSettings.spanDegrees == 10)
        #expect(render.crosstalkSettings.distanceMetres == 0.5)
        #expect(render.crosstalkSettings.seatOffsetMetres == nil)
        ListeningSetup(device: .speakers3D, placement: .desk, seatOffsetMetres: -0.2).apply(to: &render)
        #expect(render.crosstalkSettings.spanDegrees == 30)
        #expect(render.crosstalkSettings.distanceMetres == 0.8)
        #expect(render.crosstalkSettings.seatOffsetMetres == -0.2)
        ListeningSetup(device: .speakers3D, seatOffsetMetres: 0.9).apply(to: &render)
        #expect(render.crosstalkSettings.seatOffsetMetres == 0.4)   // clamped to the canceller's range
    }

    @Test func headWidthIsWrittenOnlyForBinauralAndClamped() {
        var render = RenderSettings()
        ListeningSetup(device: .headphones, headWidthMetres: 0.155).apply(to: &render)
        #expect(render.headWidthMetres == 0.155)
        ListeningSetup(device: .headphones, headWidthMetres: 0.5).apply(to: &render)
        #expect(render.headWidthMetres == 0.18)
        ListeningSetup(device: .headphones, headWidthMetres: nil).apply(to: &render)
        #expect(render.headWidthMetres == nil)

        var stereo = RenderSettings()
        stereo.headWidthMetres = 0.14
        ListeningSetup(device: .speakers, headWidthMetres: 0.17).apply(to: &stereo)
        #expect(stereo.output == .stereo)
        #expect(stereo.headWidthMetres == 0.14)   // untouched: stereo has no head
        #expect(stereo.crosstalk == nil)
    }

    @Test func headphonesLeaveTheSpeakerSettingsAlone() {
        var render = RenderSettings()
        var crosstalk = CrosstalkSettings()
        crosstalk.spanDegrees = 15
        render.crosstalk = crosstalk
        ListeningSetup(device: .headphones, placement: .desk).apply(to: &render)
        #expect(render.crosstalkSettings.spanDegrees == 15)
    }

    @Test func startsFromTheProjectAndRoundTrips() {
        var render = RenderSettings()
        render.output = .speakers3D
        var crosstalk = CrosstalkSettings()
        crosstalk.spanDegrees = 30
        crosstalk.distanceMetres = 0.8
        crosstalk.seatOffsetMetres = 0.1
        render.crosstalk = crosstalk
        render.headWidthMetres = 0.16
        let setup = ListeningSetup(render: render)
        #expect(setup.device == .speakers3D)
        #expect(setup.placement == .desk)
        #expect(setup.seatOffsetMetres == 0.1)
        #expect(setup.headWidthMetres == 0.16)
        var again = render
        setup.apply(to: &again)
        #expect(again == render)
    }

    @Test func findMyHRTFOpensOnlyForBinaural() {
        #expect(ListeningSetup(device: .headphones, findHRTF: true).opensHRTFFit)
        #expect(ListeningSetup(device: .speakers3D, findHRTF: true).opensHRTFFit)
        #expect(!ListeningSetup(device: .airPods, findHRTF: true).opensHRTFFit)
        #expect(!ListeningSetup(device: .headphones, findHRTF: false).opensHRTFFit)
    }

    @Test func summarySpeaksPlainly() {
        let lines = ListeningSetup(device: .speakers3D, placement: .desk, headWidthMetres: 0.15, seatOffsetMetres: 0.12, findHRTF: true).summaryLines
        #expect(lines.first == "You're listening on 3D Speakers.")
        #expect(lines.contains("You sit 12 cm to the right of centre."))
        #expect(lines.contains("Your head is 15 cm ear to ear."))
        #expect(lines.contains { $0.hasPrefix("Find My HRTF") })
        #expect(!ListeningSetup(device: .speakers).summaryLines.contains { $0.contains("head") })
    }
}

@Suite struct HapticLevelTests {
    private func take() -> HapticTake {
        // Left: silent for the first second, then 0.5. Right: 0.8 for the first second, then silent.
        let rate = 1000.0
        let left = (0..<2000).map { $0 < 1000 ? Float(0) : Float(0.5) }
        let right = (0..<2000).map { $0 < 1000 ? Float(-0.8) : Float(0) }
        return HapticTake(sampleRate: rate, sound: [], left: left, right: right, onsets: 0)
    }

    @Test func levelsFollowThePlayhead() {
        let t = take()
        let early = t.levels(at: 0.5)
        #expect(early.left == 0)
        #expect(abs(early.right - 0.8) < 1e-6)
        let late = t.levels(at: 1.5)
        #expect(abs(late.left - 0.5) < 1e-6)
        #expect(late.right == 0)
    }

    @Test func levelIsZeroOutsideTheTake() {
        let t = take()
        #expect(t.levels(at: -1).left == 0)
        #expect(t.levels(at: 5).right == 0)
        #expect(HapticTake.level([], sampleRate: 48000, at: 0) == 0)
        #expect(HapticTake.level([1, 1], sampleRate: 0, at: 0) == 0)
    }

    @Test func fractionMapsSecondsOntoTheLanes() {
        let t = take()
        #expect(t.fraction(at: 0) == 0)
        #expect(t.fraction(at: 1) == 0.5)
        #expect(t.fraction(at: 2) == 1)
        #expect(t.fraction(at: 2.01) == nil)
        #expect(t.fraction(at: -0.1) == nil)
    }
}
