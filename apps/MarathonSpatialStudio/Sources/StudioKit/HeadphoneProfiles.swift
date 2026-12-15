import Foundation

/// User-imported correction data only. No measurement database is bundled.
public struct HeadphoneProfile: Codable, Identifiable, Hashable, Sendable {
    public var id: UUID
    public var correction: HeadphoneEQ
    /// Exact Core Audio display names explicitly confirmed by the local user.
    /// Case, spacing, punctuation, connection suffixes and generations are significant.
    public var confirmedDeviceNames: [String]
    public init(id: UUID = UUID(), correction: HeadphoneEQ, confirmedDeviceNames: [String] = []) {
        self.id = id; self.correction = correction; self.confirmedDeviceNames = confirmedDeviceNames
    }
}

public struct HeadphoneProfileLibrary: Codable, Sendable {
    public private(set) var profiles: [HeadphoneProfile] = []
    public init() {}
    /// Returns all exact confirmed matches; ambiguity is never resolved by guessing.
    public func suggestions(forRawDeviceName name: String?) -> [HeadphoneProfile] {
        guard let name, !name.isEmpty else { return [] }
        return profiles.filter { $0.confirmedDeviceNames.contains(name) }
    }
    @discardableResult public mutating func remember(_ correction: HeadphoneEQ) -> UUID {
        if let existing = profiles.first(where: { $0.correction.name == correction.name && $0.correction.text == correction.text }) { return existing.id }
        let profile = HeadphoneProfile(correction: correction)
        profiles.append(profile)
        return profile.id
    }
    /// Must follow explicit confirmation in the app; importing does not associate a device.
    public mutating func confirm(profileID: UUID, rawDeviceName: String) {
        guard !rawDeviceName.isEmpty, let i = profiles.firstIndex(where: { $0.id == profileID }) else { return }
        if !profiles[i].confirmedDeviceNames.contains(rawDeviceName) { profiles[i].confirmedDeviceNames.append(rawDeviceName) }
    }
    public mutating func forget(profileID: UUID) { profiles.removeAll { $0.id == profileID } }
}
