import CoreHaptics
import Foundation
import Testing
@testable import StudioKit

private func tempURL(_ name: String) -> URL {
    FileManager.default.temporaryDirectory.appendingPathComponent("\(UUID().uuidString)-\(name)")
}

@Suite struct GeometryTests {
    @Test func triangulationCoversAnLShapedRoom() {
        let l = [Vec2(0, 0), Vec2(4, 0), Vec2(4, 2), Vec2(2, 2), Vec2(2, 4), Vec2(0, 4)]
        let tris = Polygon2.triangulate(l)
        #expect(tris.count == 4)
        let area = tris.reduce(0.0) { $0 + abs(Polygon2.signedArea([l[$1.0], l[$1.1], l[$1.2]])) }
        #expect(abs(area - 12) < 1e-9)
    }

    @Test func selfCrossingOutlineIsNotSimple() {
        #expect(!Polygon2.isSimple([Vec2(0, 0), Vec2(2, 2), Vec2(2, 0), Vec2(0, 2)]))
        #expect(Polygon2.isSimple([Vec2(0, 0), Vec2(2, 0), Vec2(2, 2), Vec2(0, 2)]))
    }

    @Test func splitAndRemoveKeepOneMaterialPerWall() {
        var room = Room.shoebox(width: 4, depth: 4, height: 3, walls: "brick", floor: "carpet", ceiling: "plaster")
        room.splitWall(1, at: Vec2(2, 0))
        #expect(room.outline.count == 5 && room.walls.count == 5)
        let removed = room.removeVertex(2)
        #expect(removed)
        #expect(room.outline.count == 4 && room.walls.count == 4)
    }

    @Test func roomNormalsPointInwardForEitherWinding() {
        for reversed in [false, true] {
            var room = Room.shoebox(width: 4, depth: 6, height: 3, walls: "brick", floor: "carpet", ceiling: "plaster")
            if reversed { room.outline.reverse() }
            for s in room.surfaces() {
                let toCenter = Vec3(0, 1.5, 0) - s.vertices[0]
                #expect((toCenter * s.normal).sum() > 0)
            }
        }
    }

    @Test func meshTrianglesFaceIntoTheRoom() {
        let room = Room.shoebox(width: 4, depth: 6, height: 3, walls: "brick", floor: "carpet", ceiling: "plaster")
        let mesh = ProjectCompiler.mesh(room: room, materials: MaterialLibrary.acoustic)
        #expect(mesh.triangleCount == 12)
        #expect(mesh.triangleMaterials.count == 12)
        func vertex(_ i: UInt32) -> Vec3 {
            let k = Int(i) * 3
            return Vec3(Double(mesh.positions[k]), Double(mesh.positions[k + 1]), Double(mesh.positions[k + 2]))
        }
        for t in 0..<mesh.triangleCount {
            let a = vertex(mesh.indices[3 * t]), b = vertex(mesh.indices[3 * t + 1]), c = vertex(mesh.indices[3 * t + 2])
            let u = b - a, v = c - a
            let n = Vec3(u.y * v.z - u.z * v.y, u.z * v.x - u.x * v.z, u.x * v.y - u.y * v.x)
            #expect(((Vec3(0, 1.5, 0) - a) * n).sum() > 0)
        }
    }
}

@Suite struct AcousticsTests {
    @Test func sabineMatchesHandCalculationWithoutAir() {
        // 10 x 10 x 3: V 300, S 320. All surfaces alpha 0.2 gives A = 64, so T = 0.161 * 300 / 64 = 0.7547 before air.
        var m = MaterialLibrary.acoustic[0]
        m.absorption = Array(repeating: 0.2, count: AcousticMaterial.bandsHz.count)
        let room = Room.shoebox(width: 10, depth: 10, height: 3, walls: m.id, floor: m.id, ceiling: m.id)
        let r = RoomAcoustics.reverb(room: room, materials: [m])
        #expect(abs(r.sabineSeconds[0] - 0.7547) < 0.005)
        #expect(r.eyringSeconds[0] < r.sabineSeconds[0])
        #expect(r.sabineSeconds[7] < r.sabineSeconds[0]) // air takes the top band
    }

    @Test func firstOrderShoeboxHasExactlySixPathsOfImageLength() throws {
        let room = Room.shoebox(width: 4, depth: 6, height: 3, walls: "concrete", floor: "concrete", ceiling: "concrete")
        let source = SoundSource(name: "s", position: Vec3(1, 1, 1))
        let listener = Vec3(-1, 2, -1)
        let paths = ImageSources.paths(room: room, materials: MaterialLibrary.acoustic, source: source, sourcePosition: source.position,
                                       listener: listener, maxOrder: 1)
        #expect(paths.count == 6)
        // Floor bounce: image at y = -1, so length is |(-2, 3, -2)|.
        let floor = try #require(paths.first { $0.surfaces == [.floor] })
        #expect(abs(floor.lengthMetres - (4.0 + 9 + 4).squareRoot()) < 1e-9)
        #expect(abs(floor.points[1].y) < 1e-9)
    }

    @Test func bedOrderComesFromChannelCount() {
        #expect(AmbisonicBed.order(channels: 4) == 1)
        #expect(AmbisonicBed.order(channels: 16) == 3)
        #expect(AmbisonicBed.order(channels: 1) == nil)
        #expect(AmbisonicBed.order(channels: 5) == nil)
    }

    @Test func aBlockOccludesThePathsThroughIt() {
        var room = Room.shoebox(width: 8, depth: 8, height: 3, walls: "concrete", floor: "concrete", ceiling: "concrete")
        #expect(!ImageSources.directIsOccluded(room: room, from: Vec3(-3, 1, 0), to: Vec3(3, 1, 0)))
        room.blocks.append(Block(name: "b", center: Vec3(0, 1, 0), size: Vec3(1, 2.5, 1), material: "concrete"))
        #expect(ImageSources.directIsOccluded(room: room, from: Vec3(-3, 1, 0), to: Vec3(3, 1, 0)))
    }

    @Test func listenerBasisIsOrthonormalAndFacesMinusZ() {
        var l = Listener(position: .zero)
        #expect(abs(l.forward.z + 1) < 1e-12)
        l.yawDegrees = 37; l.pitchDegrees = 21
        #expect(abs((l.forward * l.up).sum()) < 1e-12)
        #expect(abs((l.forward * l.forward).sum() - 1) < 1e-12)
        #expect(abs((l.up * l.up).sum() - 1) < 1e-12)
    }

    @Test func orbitVelocityMatchesCircumference() {
        var p = SpatialProject.starter()
        p.sources[0].motion = .orbit(center: Vec2(0, 0), radius: 2, periodSeconds: 4)
        let v = ProjectCompiler.frame(project: p, time: 1).sources[0].velocity
        #expect(abs((v * v).sum().squareRoot() - 2 * Double.pi * 2 / 4) < 1e-3)
    }
}

@Suite struct DocumentTests {
    @Test func projectRoundTripsThroughJSON() throws {
        var p = SpatialProject.starter()
        p.sources[0].motion = .shuttle(offset: Vec3(1, 2, 3), periodSeconds: 5)
        p.bodies.append(SoundingBody(name: "b", material: "steel", position: Vec3(1, 1, 1), size: Vec3(0.5, 0.3, 0.002)))
        p.strikes.append(Strike(body: p.bodies[0].id, timeSeconds: 1.5, u: 0.2, v: 0.8, impulseNs: 0.1, contactSeconds: 0.002))
        #expect(try ProjectPackage.decode(ProjectPackage.encode(p)) == p)
    }

    @Test func threeDSpeakersRoundTripAndOldDocumentsTakeTheDefaults() throws {
        var p = SpatialProject.starter()
        p.render.output = .speakers3D
        p.render.crosstalkSettings.spanDegrees = 30
        p.render.crosstalkSettings.headTracking = true
        #expect(try ProjectPackage.decode(ProjectPackage.encode(p)) == p)
        // A document from before 3D speakers has no crosstalk settings at all.
        let old = try JSONEncoder().encode(RenderSettings())
        var json = try #require(JSONSerialization.jsonObject(with: old) as? [String: Any])
        json.removeValue(forKey: "crosstalk")
        let settings = try JSONDecoder().decode(RenderSettings.self, from: JSONSerialization.data(withJSONObject: json))
        #expect(settings.crosstalk == nil && settings.crosstalkSettings == CrosstalkSettings())
        #expect(RenderPreset.builtIn.contains { $0.id == "laptop3d" && $0.settings.output == .speakers3D })
        #expect(OutputMode.speakers3D.isBinaural && !OutputMode.stereo.isBinaural)
    }

    @Test func newerFormatIsRefusedRatherThanMisread() throws {
        var p = SpatialProject.starter()
        p.version = SpatialProject.formatVersion + 1
        #expect(throws: ProjectPackage.Failure.self) { try ProjectPackage.decode(ProjectPackage.encode(p)) }
    }

    @Test func packageCarriesItsAudio() async throws {
        let dirA = tempURL("a"), dirB = tempURL("b")
        defer { try? FileManager.default.removeItem(at: dirA); try? FileManager.default.removeItem(at: dirB) }
        let source = ClipStore(directory: dirA)
        let wav = tempURL("clip.wav")
        defer { try? FileManager.default.removeItem(at: wav) }
        let writer = try WAVWriter(url: wav, format: .pcm16, sampleRate: 48000, channels: 1)
        try TestSignal.tone440.generate(sampleRate: 48000, seconds: 0.1).withUnsafeBufferPointer { try writer.append($0) }
        _ = try writer.finish()
        let clip = try await source.importFile(wav)
        #expect(clip.frames == 4800 && clip.channels == 1 && clip.sampleRate == 48000)

        var p = SpatialProject.starter()
        p.clips = [clip]
        let wrapper = try ProjectPackage.write(p, store: source)
        let dest = ClipStore(directory: dirB)
        let read = try ProjectPackage.read(wrapper, store: dest)
        #expect(read.clips == [clip])
        #expect(try await dest.decode(clip).frames == 4800)
    }
}

@Suite struct BodyTests {
    @Test func modelNameFollowsTheLibraryRule() {
        func name(_ s: Vec3, wall: Double = 0) -> String {
            SoundingBody(name: "b", material: "steel", position: .zero, size: s, wallThicknessM: wall).modelName
        }
        #expect(name(Vec3(0.6, 0.4, 0.003)) == "Plate")
        #expect(name(Vec3(0.3, 0.02, 0.02)) == "Bar")
        #expect(name(Vec3(0.4, 0.2, 0.2)) == "Block")
        #expect(name(Vec3(0.4, 0.2, 0.2), wall: 0.002) == "Panel")
    }

    @Test func thinWallCountsForMass() {
        let solid = SoundingBody(name: "b", material: "steel", position: .zero, size: Vec3(1, 1, 0.5))
        let panel = SoundingBody(name: "b", material: "steel", position: .zero, size: Vec3(1, 1, 0.5), wallThicknessM: 0.01)
        #expect(solid.massKg(density: 1000) == 500)
        #expect(panel.massKg(density: 1000) == 10)
    }
}

@Suite struct AudioFileTests {
    /// Read fields straight from the bytes, so the check is independent of the writer.
    private func field32(_ d: Data, _ at: Int) -> UInt32 { d[at..<(at + 4)].enumerated().reduce(0) { $0 | UInt32($1.element) << (8 * UInt32($1.offset)) } }

    @Test func headerAndSizesAreCorrect() throws {
        let url = tempURL("h.wav")
        defer { try? FileManager.default.removeItem(at: url) }
        let w = try WAVWriter(url: url, format: .pcm24, sampleRate: 44100, channels: 2)
        try [Float](repeating: 0.25, count: 200).withUnsafeBufferPointer { try w.append($0) }
        let s = try w.finish()
        let d = try Data(contentsOf: url)
        #expect(s.frames == 100 && s.peak == 0.25 && s.clippedSamples == 0)
        #expect(d.count == 44 + 600 && field32(d, 4) == 36 + 600 && field32(d, 40) == 600 && field32(d, 24) == 44100)
    }

    @Test func fixedPointCountsClipsAndFloatKeepsThem() throws {
        for (format, clipped) in [(WAVFormat.pcm16, Int64(1)), (.float32, 0)] {
            let url = tempURL("c.wav")
            defer { try? FileManager.default.removeItem(at: url) }
            let w = try WAVWriter(url: url, format: format, sampleRate: 48000, channels: 2)
            try [Float](arrayLiteral: 2, 0).withUnsafeBufferPointer { try w.append($0) }
            let s = try w.finish()
            #expect(s.clippedSamples == clipped && s.peak == 2)
        }
    }

    @Test func signalsAreDeterministicAndBounded() {
        for signal in TestSignal.allCases {
            let a = signal.generate(sampleRate: 48000, seconds: 1), b = signal.generate(sampleRate: 48000, seconds: 1)
            #expect(a == b)
            #expect(a.count == 48000)
            #expect(a.allSatisfy { abs($0) <= 1 })
        }
    }
}

/// Records what the exporter asks for. Its output is a ramp, to prove the samples reach the file unchanged; it is a test
/// double for the boundary and says nothing about the sound of the library.
private final class RecordingEngine: SpatialEngine, @unchecked Sendable {
    let status = EngineStatus(name: "Test", version: "0", canPlay: false, canRender: true, canStrike: true, hasLateReverb: false, limitation: nil)
    let preferredSampleRate = 48000.0
    var configured: EngineConfiguration?
    var request: RenderRequest?
    var failAfterBlocks: Int?

    func hrtfSets() async -> [HRTFSetInfo] { [] }
    func importHRTF(_ url: URL) async throws -> HRTFSetInfo { throw CocoaError(.featureUnsupported) }
    func configure(_ c: EngineConfiguration) async throws {}
    func play(from seconds: Double) async throws {}
    func stop() async {}
    func update(_ frame: EngineFrame) {}
    func strike(_ strike: Strike) {}
    func scrape(body: UUID, u: Double, v: Double, speedMetresPerSecond: Double, normalForceN: Double) {}
    func endScrape(body: UUID) {}
    func meters() -> MeterFrame { MeterFrame() }
    func setHeadOrientation(_ quaternion: SIMD4<Float>) {}
    func modes(of body: UUID) async -> [BodyMode] { [] }
    func measuredRoom() async -> MeasuredRoom? { nil }
    func render(_ configuration: EngineConfiguration, _ request: RenderRequest) -> AsyncThrowingStream<RenderBlock, Error> {
        configured = configuration
        self.request = request
        let fail = failAfterBlocks
        return AsyncThrowingStream { c in
            let total = Int64(request.durationSeconds * 48000)
            var done: Int64 = 0, blocks = 0
            while done < total {
                let n = min(Int64(request.blockFrames), total - done)
                c.yield(RenderBlock(samples: [Float](repeating: 0.5, count: Int(n) * 2), framesDone: done + n, framesTotal: total))
                done += n; blocks += 1
                if let fail, blocks >= fail {
                    c.finish(throwing: CocoaError(.fileWriteUnknown))
                    return
                }
            }
            c.finish()
        }
    }
}

@Suite struct ExportTests {
    @Test func exportCarriesTailAndOnlyStrikesInRange() async throws {
        var p = SpatialProject.starter()
        let b = SoundingBody(name: "b", material: "steel", position: .zero, size: Vec3(0.3, 0.02, 0.02))
        p.bodies = [b]
        p.strikes = [Strike(body: b.id, timeSeconds: 0.5, u: 0.5, v: 0.5, impulseNs: 1, contactSeconds: 0.001),
                     Strike(body: b.id, timeSeconds: 5, u: 0.5, v: 0.5, impulseNs: 1, contactSeconds: 0.001)]
        var o = ExportOptions()
        o.durationSeconds = 1; o.tailSeconds = 0.5
        let url = tempURL("x.wav")
        defer { try? FileManager.default.removeItem(at: url) }
        let engine = RecordingEngine()
        let r = try await Exporter.export(project: p, engine: engine, store: ClipStore(directory: tempURL("s")), options: o, to: url) { _ in }
        #expect(r.summary.frames == 72000 && r.summary.peak == 0.5)
        #expect(engine.request?.strikes.count == 1)
        #expect(engine.configured?.bodies.count == 1)
    }

    @Test func failedExportLeavesNoFile() async throws {
        let url = tempURL("f.wav")
        let engine = RecordingEngine()
        engine.failAfterBlocks = 2
        await #expect(throws: (any Error).self) {
            try await Exporter.export(project: .starter(), engine: engine, store: ClipStore(directory: tempURL("s")), options: ExportOptions(), to: url) { _ in }
        }
        #expect(!FileManager.default.fileExists(atPath: url.path))
    }

    @Test func unavailableEngineRefusesToRender() async {
        let url = tempURL("u.wav")
        await #expect(throws: UnavailableEngine.Missing.self) {
            try await Exporter.export(project: .starter(), engine: UnavailableEngine(reason: "off"), store: ClipStore(directory: tempURL("s")), options: ExportOptions(), to: url) { _ in }
        }
        #expect(!FileManager.default.fileExists(atPath: url.path))
    }
}

@Suite struct HapticsTests {
    @Test func aProjectSavedBeforeHapticsStillOpens() throws {
        var p = SpatialProject.starter()
        p.haptics = nil
        var json = try #require(try JSONSerialization.jsonObject(with: JSONEncoder().encode(p)) as? [String: Any])
        json.removeValue(forKey: "haptics")
        let old = try JSONDecoder().decode(SpatialProject.self, from: JSONSerialization.data(withJSONObject: json))
        #expect(old.haptics == nil)
        var settings = HapticFeelSettings()
        settings.character = .explosion
        settings.hits = 1.5
        p.haptics = settings
        #expect(try JSONDecoder().decode(SpatialProject.self, from: JSONEncoder().encode(p)).haptics == settings)
    }

    @Test func aTakeReportsItsShape() {
        let take = HapticTake(sampleRate: 100, sound: [], left: [0, 0.5, 0, 0], right: [0, 0, 0, 0], onsets: 1)
        #expect(take.seconds == 0.04)
        #expect(take.peak == 0.5)
        #expect(take.balance == -1)
        #expect(HapticTake.overview([0, -0.2, 0.9, 0.1], buckets: 2) == [0.2, 0.9])
        #expect(HapticTake.overview([], buckets: 4).isEmpty)
        #expect(HapticCharacter.allCases.allSatisfy { !$0.title.isEmpty && !$0.summary.isEmpty })
    }
}

@Suite struct HRTFFitTests {
    @Test func everySetPlaysFrontAndBehindInAShuffledOrder() {
        let fit = HRTFFit(candidates: ["a", "b", "c"], seed: 7)
        #expect(fit.trials.count == 12 && Set(fit.trials.map(\.id)) == Set(0..<12))
        for set in ["a", "b", "c"] {
            #expect(fit.trials.filter { $0.set == set && $0.side == .front }.count == 2)
            #expect(fit.trials.filter { $0.set == set && $0.side == .behind }.count == 2)
        }
        #expect(fit.trials.map(\.set) != ["a", "a", "a", "a", "b", "b", "b", "b", "c", "c", "c", "c"])
        #expect(HRTFFit(candidates: ["a", "b", "c"], seed: 7) == fit)
        #expect(fit.trials.allSatisfy { ($0.side == .front) == (abs($0.azimuthDegrees) < 90) })
    }

    @Test func theSetHeardRightMostOftenWins() {
        var fit = HRTFFit(candidates: ["sphere", "ku100", "kemar"], seed: 3)
        #expect(fit.best == nil)
        while let t = fit.current {
            // Right on ku100, half right on kemar, always "front" on the sphere.
            switch t.set {
            case "ku100": fit.answer(t.side)
            case "kemar": fit.answer(t.azimuthDegrees > 0 ? t.side : (t.side == .front ? .behind : .front))
            default: fit.answer(.front)
            }
        }
        #expect(fit.isFinished && fit.best == "ku100")
        #expect(fit.scores.map(\.correct) == [4, 2, 2] && fit.scores.map(\.set) == ["ku100", "sphere", "kemar"])
        fit.undo()
        #expect(!fit.isFinished && fit.best == nil && fit.answeredCount == 11)
    }
}

@Suite struct HapticPatternTests {
    private func take(_ f: (Double) -> Double, seconds: Double = 2) -> HapticTake {
        let rate = 3000.0
        let s = (0..<Int(rate * seconds)).map { Float(f(Double($0) / rate)) }
        return HapticTake(sampleRate: rate, sound: s, left: s, right: s, onsets: 0)
    }

    @Test func hitsBecomeTransientsAndTheBodyAContinuousEvent() throws {
        // A 150 Hz buzz with a hit every half second.
        let t = take { t in
            let local = t.truncatingRemainder(dividingBy: 0.5)
            return (0.15 + 0.8 * exp(-local / 0.03)) * sin(2 * .pi * 150 * t)
        }
        let a = HapticPattern.analyse(t)
        #expect(a.transients.count == 4)
        #expect(a.transients.allSatisfy { abs($0.time.truncatingRemainder(dividingBy: 0.5)) < 0.03 })
        #expect(a.sharpness[50] > 0.4 && a.sharpness[50] < 0.75)  // 150 Hz on a 60-300 Hz scale
        let doc = HapticPattern.ahap(t)
        let pattern = try #require(doc["Pattern"] as? [[String: Any]])
        let events = pattern.compactMap { $0["Event"] as? [String: Any] }
        #expect(events.filter { $0["EventType"] as? String == "HapticContinuous" }.count == 1)
        #expect(events.filter { $0["EventType"] as? String == "HapticTransient" }.count == 4)
        let curves = pattern.compactMap { $0["ParameterCurve"] as? [String: Any] }
        #expect(!curves.isEmpty && curves.allSatisfy { (($0["ParameterCurveControlPoints"] as? [Any])?.count ?? 99) <= 16 })
        #expect(try JSONSerialization.jsonObject(with: HapticPattern.ahapData(t)) is [String: Any])
    }

    @Test func coreHapticsLoadsTheExport() throws {
        let t = take { t in (0.2 + 0.8 * exp(-t.truncatingRemainder(dividingBy: 0.25) / 0.02)) * sin(2 * .pi * 120 * t) }
        let url = FileManager.default.temporaryDirectory.appendingPathComponent("\(UUID().uuidString).ahap")
        try HapticPattern.ahapData(t).write(to: url)
        defer { try? FileManager.default.removeItem(at: url) }
        let pattern = try CHHapticPattern(contentsOf: url)
        #expect(pattern.duration > 1.5)
    }

    @Test func silenceGivesAnEmptyPatternAndGapsSplitEvents() throws {
        let silent = HapticPattern.ahap(take { _ in 0 })
        #expect((silent["Pattern"] as? [Any])?.isEmpty == true)
        let twoBursts = HapticPattern.ahap(take({ t in (t < 0.4 || (t > 2 && t < 2.4)) ? 0.5 * sin(2 * .pi * 100 * t) : 0 }, seconds: 3))
        let events = (twoBursts["Pattern"] as? [[String: Any]] ?? []).compactMap { $0["Event"] as? [String: Any] }
        #expect(events.filter { $0["EventType"] as? String == "HapticContinuous" }.count == 2)
    }
}

@Suite struct PadStreamTests {
    @Test func aTakeBecomesTheThreeKilohertzStream() {
        let rate = 48000.0
        let left = (0..<48000).map { Float(0.8 * sin(2 * Double.pi * 150 * Double($0) / rate)) }
        let right = (0..<48000).map { Float(0.8 * sin(2 * Double.pi * 1900 * Double($0) / rate)) }
        let s = HapticTake(sampleRate: rate, sound: [], left: left, right: right, onsets: 0).interleaved3k()
        #expect(s.count == 6000)
        let l = stride(from: 3000, to: 6000, by: 2).map { Double(s[$0]) }, r = stride(from: 3001, to: 6000, by: 2).map { Double(s[$0]) }
        let rms = { (x: [Double]) in (x.reduce(0) { $0 + $1 * $1 } / Double(x.count)).squareRoot() }
        #expect(rms(l) > 0.45 && rms(l) < 0.6)   // 150 Hz passes
        #expect(rms(r) < 0.15)                    // 1.9 kHz, above the 3 kHz stream's band, is mostly gone
    }
}

@Suite struct OutputProcessingTests {
    @Test func outputSettingsAndSourceWidthRoundTrip() throws {
        var p = SpatialProject.starter()
        p.render.processing.dynamics = .smallSpeakers
        p.render.processing.loudnessTargetLUFS = -16
        p.render.processing.quietListening = true
        p.render.processing.virtualizer = true
        p.render.processing.virtualizerAngleDegrees = 22
        p.render.processing.virtualizerRoom = 0.6
        p.sources[0].width = 75
        let back = try ProjectPackage.decode(ProjectPackage.encode(p))
        #expect(back == p)
        #expect(back.render.processing.virtualizerAngleDegrees == 22 && back.sources[0].width == 75)
    }

    @Test func oldDocumentsOpenAndNothingIsWrittenUntilChanged() throws {
        var p = SpatialProject.starter()
        let json = try #require(try JSONSerialization.jsonObject(with: JSONEncoder().encode(p)) as? [String: Any])
        let render = try #require(json["render"] as? [String: Any])
        let source = try #require((json["sources"] as? [[String: Any]])?.first)
        // Untouched, a document carries neither field: it is byte-for-byte what an older Studio wrote.
        #expect(render["outputProcessing"] == nil && source["widthDegrees"] == nil)
        let old = try JSONDecoder().decode(SpatialProject.self, from: JSONSerialization.data(withJSONObject: json))
        #expect(old.render.outputProcessing == nil && old.render.processing == OutputProcessing() && old.render.processing.isNeutral)
        #expect(old.sources[0].widthDegrees == nil && old.sources[0].width == 0)
        // Reading the defaults writes nothing.
        _ = p.render.processing.dynamics
        #expect(p.render.outputProcessing == nil)
        // A partial block from a later or earlier Studio takes the defaults for what it lacks.
        let partial = try JSONDecoder().decode(OutputProcessing.self, from: Data(#"{"quietListening":true,"dynamics":"futurePreset"}"#.utf8))
        #expect(partial.quietListening && partial.dynamics == .off && partial.virtualizerAngleDegrees == 30)
        p.sources[0].width = 400
        #expect(p.sources[0].width == 180)
    }

    @Test func stereoClipsCanBeBeds() {
        #expect(AmbisonicBed.canPlay(channels: 2) && AmbisonicBed.canPlay(channels: 4) && AmbisonicBed.canPlay(channels: 16))
        #expect(!AmbisonicBed.canPlay(channels: 1) && !AmbisonicBed.canPlay(channels: 3))
    }
}
