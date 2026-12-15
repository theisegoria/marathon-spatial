import Foundation

public struct ListeningCheckPack: Codable, Sendable {
    public var schema: Int
    public var libraryVersion: String
    public var pairs: [ListeningCheckPair]
    private static let knownPairs: Set<String> = [
        "extent", "magls", "crosstalk", "virtual-bass", "dynamics", "equal-loudness", "virtualizer",
        "headphone-eq", "room-floor", "head-width", "late-field", "hrtf-preference", "renderer-comparison"
    ]
    public func validate() throws {
        guard schema == 1, libraryVersion.wholeMatch(of: /[0-9]+[.][0-9]+[.][0-9]+/) != nil, !pairs.isEmpty, Set(pairs.map(\.id)).count == pairs.count else { throw ListeningCheckError.invalidPack }
        for pair in pairs {
            guard Self.knownPairs.contains(pair.id), pair.off != pair.on, pair.offLUFS.isFinite, pair.onLUFS.isFinite,
                  abs(pair.offLUFS - pair.onLUFS) <= 0.2 else { throw ListeningCheckError.invalidPack }
            for name in [pair.off, pair.on] {
                guard !name.isEmpty, name == URL(fileURLWithPath: name).lastPathComponent,
                      name.lowercased().hasSuffix(".wav"), !name.contains("..") else { throw ListeningCheckError.invalidPack }
            }
        }
    }
    /// The key stays on the device. Different HRTF or renderer trials can use the same library version.
    public func localAudioKey(in folder: URL) throws -> String {
        try validate()
        let root = folder.resolvingSymlinksInPath().standardizedFileURL
        return try pairs.map { pair in
            let hashes = try [pair.off, pair.on].map { name in
                let url = root.appendingPathComponent(name).resolvingSymlinksInPath()
                guard url.deletingLastPathComponent().standardizedFileURL.path == root.path else { throw ListeningCheckError.invalidPack }
                return try ClipStore.sha256(of: url)
            }
            guard hashes[0] != hashes[1] else { throw ListeningCheckError.invalidPack }
            return pair.id + "-" + hashes.joined(separator: "-")
        }.joined(separator: "/")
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
    public var localAudioKey: String?
    public init(device: String, packVersion: String, results: [ListeningCheckResult], localAudioKey: String? = nil) {
        self.localAudioKey = localAudioKey
        self.device = device; self.packVersion = packVersion; self.results = results
    }
    public func anonymousJSON() throws -> Data {
        struct Export: Encodable { var schema = 1; var libraryVersion: String; var results: [ListeningCheckResult] }
        let encoder = JSONEncoder(); encoder.outputFormatting = [.prettyPrinted, .sortedKeys]
        return try encoder.encode(Export(libraryVersion: packVersion, results: results))
    }
}
