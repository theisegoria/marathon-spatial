import Foundation

public struct ListeningCheckPack: Codable, Sendable {
    public var schema: Int
    public var libraryVersion: String
    public var pairs: [ListeningCheckPair]
    public func validate() throws {
        guard schema == 1, !pairs.isEmpty, Set(pairs.map(\.id)).count == pairs.count else { throw ListeningCheckError.invalidPack }
        for pair in pairs {
            guard !pair.id.isEmpty, pair.offLUFS.isFinite, pair.onLUFS.isFinite,
                  abs(pair.offLUFS - pair.onLUFS) <= 0.2 else { throw ListeningCheckError.invalidPack }
            for name in [pair.off, pair.on] {
                guard !name.isEmpty, name == URL(fileURLWithPath: name).lastPathComponent,
                      name.lowercased().hasSuffix(".wav"), !name.contains("..") else { throw ListeningCheckError.invalidPack }
            }
        }
    }
}
public enum ListeningCheckError: Error { case invalidPack }
public struct ListeningCheckPair: Codable, Identifiable, Sendable {
    public var id: String
    public var cue: String
    public var off: String
    public var on: String
    public var offLUFS: Double
    public var onLUFS: Double
}
public enum ListeningCheckVerdict: String, Codable, CaseIterable, Sendable {
    case preferA, preferB, noDifference, unsure
}
public struct ListeningCheckResult: Codable, Sendable {
    public var pair: String
    public var verdict: ListeningCheckVerdict
    public var aIsOn: Bool
    public var preferredOn: Bool? {
        switch verdict { case .preferA: aIsOn; case .preferB: !aIsOn; default: nil }
    }
    public init(pair: String, verdict: ListeningCheckVerdict, aIsOn: Bool) {
        self.pair = pair; self.verdict = verdict; self.aIsOn = aIsOn
    }
}
/// Local device names are never included in the anonymous export.
public struct ListeningCheckDeviceRecord: Codable, Sendable {
    public var device: String
    public var packVersion: String
    public var results: [ListeningCheckResult]
    public init(device: String, packVersion: String, results: [ListeningCheckResult]) {
        self.device = device; self.packVersion = packVersion; self.results = results
    }
    public func anonymousJSON() throws -> Data {
        struct Export: Encodable { var schema = 1; var libraryVersion: String; var results: [ListeningCheckResult] }
        let encoder = JSONEncoder(); encoder.outputFormatting = [.prettyPrinted, .sortedKeys]
        return try encoder.encode(Export(libraryVersion: packVersion, results: results))
    }
}
