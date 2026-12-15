import Foundation
import Testing
@testable import StudioKit

struct HeadphoneProfileTests {
    private var correction: HeadphoneEQ { .init(name: "User supplied", text: "Filter 1: ON PK Fc 1000 Hz Gain -2 dB Q 1") }
    @Test func importDoesNotGuessOrConfirmDevice() {
        var library = HeadphoneProfileLibrary()
        library.remember(correction)
        #expect(library.suggestions(forRawDeviceName: "User supplied").isEmpty)
        #expect(library.suggestions(forRawDeviceName: nil).isEmpty)
        #expect(library.suggestions(forRawDeviceName: "").isEmpty)
    }
    @Test func matchesOnlyExactConfirmedName() {
        var library = HeadphoneProfileLibrary()
        let id = library.remember(correction)
        library.confirm(profileID: id, rawDeviceName: "Example Headphones USB")
        #expect(library.suggestions(forRawDeviceName: "Example Headphones USB").count == 1)
        for name in ["example headphones usb", "Example Headphones", "Example Headphones USB ", "Example Headphones 2 USB", "Example Headphones Bluetooth"] {
            #expect(library.suggestions(forRawDeviceName: name).isEmpty)
        }
    }
    @Test func preservesAmbiguityAndRoundTripsLocally() throws {
        var library = HeadphoneProfileLibrary()
        let first = library.remember(correction)
        #expect(library.remember(correction) == first)
        let second = library.remember(.init(name: "Alternative", text: "Filter 1: ON PK Fc 1000 Hz Gain -3 dB Q 1"))
        library.confirm(profileID: first, rawDeviceName: "Exact device")
        library.confirm(profileID: second, rawDeviceName: "Exact device")
        let decoded = try JSONDecoder().decode(HeadphoneProfileLibrary.self, from: JSONEncoder().encode(library))
        #expect(decoded.suggestions(forRawDeviceName: "Exact device").count == 2)
        library.forget(profileID: first)
        #expect(library.suggestions(forRawDeviceName: "Exact device").map(\.id) == [second])
    }
}
