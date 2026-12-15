import Foundation
import Testing
@testable import StudioKit

struct ListeningCheckTests {
    @Test func anonymousExportExcludesDeviceAndPaths() throws {
        let record = ListeningCheckDeviceRecord(device: "Private device / serial / name", packVersion: "test", results: [.init(pair: "extent", verdict: .preferA, aIsOn: true)], localAudioKey: "Private audio key")
        let json = String(decoding: try record.anonymousJSON(), as: UTF8.self)
        #expect(!json.contains("Private"))
        #expect(!json.contains("device"))
        #expect(record.results[0].preferredOn == true)
        #expect(ListeningCheckResult(pair: "x", verdict: .noDifference, aIsOn: true).preferredOn == nil)
    }
    @Test func rejectsTraversalAndBadMatching() throws {
        let data = Data("""
        {"schema":1,"libraryVersion":"0.3.0","pairs":[{"id":"extent","cue":"cue","off":"../private.wav","on":"on.wav","offLUFS":-25,"onLUFS":-25}]}
        """.utf8)
        let pack = try JSONDecoder().decode(ListeningCheckPack.self, from: data)
        #expect(throws: ListeningCheckError.self) { try pack.validate() }
        let badMatch = Data(String(decoding: data, as: UTF8.self).replacingOccurrences(of: "../private.wav", with: "off.wav").replacingOccurrences(of: "\"onLUFS\":-25", with: "\"onLUFS\":-20").utf8)
        #expect(throws: ListeningCheckError.self) { try JSONDecoder().decode(ListeningCheckPack.self, from: badMatch).validate() }
    }

    @Test func trialsFollowTheirAudioAndRejectIdenticalConditions() throws {
        let dir = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString, isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: dir) }
        let pack = ListeningCheckPack(schema: 1, libraryVersion: "0.3.0", pairs: [
            .init(id: "hrtf-preference", cue: "Listen", off: "a.wav", on: "b.wav", offLUFS: -25, onLUFS: -25)
        ])
        try Data([1]).write(to: dir.appendingPathComponent("a.wav"))
        let b = dir.appendingPathComponent("b.wav")
        try Data([2]).write(to: b)
        let first = try pack.localAudioKey(in: dir)
        try Data([3]).write(to: b)
        #expect(try pack.localAudioKey(in: dir) != first)
        try Data([1]).write(to: b)
        #expect(throws: ListeningCheckError.self) { try pack.localAudioKey(in: dir) }
    }
}
