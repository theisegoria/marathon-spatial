import Foundation
import Testing
@testable import StudioKit

@Suite struct ListeningRoomTests {
    private func keys(_ r: RenderSettings) throws -> Set<String> {
        let json = try JSONSerialization.jsonObject(with: JSONEncoder().encode(r)) as? [String: Any]
        return Set(json?.keys.map { $0 } ?? [])
    }

    @Test func roomAndPredictionRoundTripAndAreNotWrittenUntilChanged() throws {
        let plain = RenderSettings()
        #expect(try !keys(plain).contains("listeningRoom") && !keys(plain).contains("headPrediction"))
        #expect(plain.headPredictionEnabled && plain.matchedRoom == nil)

        var p = SpatialProject.starter()
        p.render.roomFloorDB = -20
        p.render.listeningRoom = ListeningRoom(.office)
        p.render.headPredictionEnabled = false
        #expect(try ProjectPackage.decode(ProjectPackage.encode(p)) == p)
        #expect(p.render.matchedRoom?.kind == .office && p.render.headPrediction == false)

        let fit = RoomRecordingFit(name: "Den", rt60Seconds: 0.42, t20Seconds: 0.41, t30Seconds: 0.43, edtSeconds: 0.38, drrDB: 2.5,
                                   brightness: 0.7, earlyDensity: 0.6, volumeM3: 60)
        p.render.listeningRoom = ListeningRoom(recording: fit)
        #expect(try ProjectPackage.decode(ProjectPackage.encode(p)) == p)
        #expect(p.render.listeningRoom?.title == "Den" && fit.brightnessWord == "warm")

        // Turning prediction back on writes nothing again.
        p.render.headPredictionEnabled = true
        #expect(p.render.headPrediction == nil)
    }

    @Test func oldDocumentsOpenWithDefaultRoomAndPredictionOn() throws {
        var r = RenderSettings()
        r.roomFloorDB = -20
        var json = try #require(JSONSerialization.jsonObject(with: JSONEncoder().encode(r)) as? [String: Any])
        json.removeValue(forKey: "listeningRoom")
        json.removeValue(forKey: "headPrediction")
        let old = try JSONDecoder().decode(RenderSettings.self, from: JSONSerialization.data(withJSONObject: json))
        #expect(old.listeningRoom == nil && old.headPredictionEnabled && old.roomFloorDB == -20)
    }

    @Test func aRoomFromANewerVersionOrWithoutItsRecordingStillOpens() throws {
        let future = try JSONDecoder().decode(ListeningRoom.self, from: Data(#"{"kind":"cathedral","extra":1}"#.utf8))
        #expect(future.kind == .livingRoom)
        let orphan = try JSONDecoder().decode(ListeningRoom.self, from: Data(#"{"kind":"recording"}"#.utf8))
        #expect(orphan.kind == .livingRoom && orphan.recording == nil)
    }

    @Test func onlyHeadphonesWithTheFloorOnMatchARoom() {
        var r = RenderSettings()
        r.listeningRoom = ListeningRoom(.bedroom)
        #expect(r.matchedRoom == nil)  // floor off
        r.roomFloorDB = -20
        #expect(r.matchedRoom?.kind == .bedroom)
        r.output = .appleSpatial
        #expect(r.matchedRoom == nil)
        r.output = .speakers3D
        #expect(r.matchedRoom == nil)
        // The reference side of A/B drops it with the floor.
        r.output = .binaural
        #expect(r.referenceStereo().listeningRoom == nil)
    }

    @Test func everyPresetHasAPlainOneLineDescription() {
        #expect(ListeningRoomKind.presets.count == 5 && !ListeningRoomKind.presets.contains(.recording))
        for kind in ListeningRoomKind.allCases {
            #expect(!kind.title.isEmpty && !kind.summary.isEmpty && !kind.summary.contains("\n") && kind.summary.count < 100)
        }
    }

    @Test func latencyReadoutSaysWhetherTheLagIsHeard() {
        let none = HeadLatencyReadout()
        #expect(!none.hasData && !none.isImperceptible && none.summary == "–" && none.verdict.contains("Play"))
        let quick = HeadLatencyReadout(lastMs: 30, meanMs: 28.4, p95Ms: 41.2, maxMs: 55, blocks: 200)
        #expect(quick.hasData && quick.isImperceptible && quick.summary == "28 ms mean · 41 ms p95" && quick.verdict == "Imperceptible")
        let slow = HeadLatencyReadout(meanMs: 52, p95Ms: 75, blocks: 10)
        #expect(!slow.isImperceptible && slow.verdict.contains("lag"))
        #expect(HeadLatencyReadout.explanation.contains("60 ms"))
    }

    @Test func coreMotionTimeConvertsToHostTicks() {
        #expect(HostTime.ticks(uptimeSeconds: 0) == 0 && HostTime.ticks(uptimeSeconds: -1) == 0 && HostTime.ticks(uptimeSeconds: .nan) == 0)
        // ProcessInfo's uptime is the clock Core Motion stamps with; mach_absolute_time counts it in ticks.
        let ticks = HostTime.ticks(uptimeSeconds: ProcessInfo.processInfo.systemUptime)
        let now = mach_absolute_time()
        let apartNs = Double(now > ticks ? now - ticks : ticks - now) / HostTime.ticksPerNanosecond
        #expect(apartNs < 50e6)
    }
}
