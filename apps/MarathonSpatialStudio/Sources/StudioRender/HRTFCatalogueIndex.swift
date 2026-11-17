import CStudioBridge
import Foundation
import StudioKit

/// The library's HRTF catalogue (ms_hrtf_catalogue_*): a few hundred bytes per head, so a field for Find My HRTF can be chosen from
/// hundreds of heads while only the head being played is ever loaded.
public final class HRTFCatalogueIndex: @unchecked Sendable {
    public struct Entry: Sendable, Equatable, Identifiable {
        public var id: String
        public var name: String
        public var licence: String
        /// Measured, or else implied by the head's interaural delays.
        public var headWidthMetres: Double
        public var widthIsMeasured: Bool
        /// Microseconds at 0, 15, ... 180 degrees to the right.
        public var itdMicroseconds: [Double]
        /// The first pinna notch ahead at -30, 0 and +30 degrees elevation, Hz; 0 where there is none.
        public var notchHz: [Double]
    }
    /// A listener's sizes in metres; nil is unknown.
    public struct Listener: Sendable, Equatable {
        public var headWidthMetres: Double?
        public var headDepthMetres: Double?
        public var pinnaHeightMetres: Double?
        public init(headWidthMetres: Double? = nil, headDepthMetres: Double? = nil, pinnaHeightMetres: Double? = nil) {
            self.headWidthMetres = headWidthMetres
            self.headDepthMetres = headDepthMetres
            self.pinnaHeightMetres = pinnaHeightMetres
        }
        var c: ms_hrtf_anthropometry {
            ms_hrtf_anthropometry(head_width_m: Float(headWidthMetres ?? 0), head_depth_m: Float(headDepthMetres ?? 0), pinna_height_m: Float(pinnaHeightMetres ?? 0))
        }
    }

    private let handle: OpaquePointer
    private let lock = NSLock()

    private init(_ handle: OpaquePointer) { self.handle = handle }
    deinit { ms_hrtf_catalogue_destroy(handle) }

    public static func empty() throws -> HRTFCatalogueIndex {
        var h: OpaquePointer?
        try check(ms_hrtf_catalogue_create(&h), "Making the HRTF catalogue")
        return HRTFCatalogueIndex(h!)
    }

    public static func load(_ url: URL) throws -> HRTFCatalogueIndex {
        var h: OpaquePointer?
        try check(ms_hrtf_catalogue_load(url.path, &h), "Reading the HRTF catalogue")
        return HRTFCatalogueIndex(h!)
    }

    /// Describes each set by id, loading one at a time: shipped or imported packs (HRTFCatalog), and sphere ids
    /// (HRTFSphereVariant). Ids it cannot load are left out. Starts from the shipped catalogue file, when there is one, so its entries
    /// (and their measured sizes) need not be recomputed.
    public static func build(ids: [String], rate: Double = 48000) throws -> HRTFCatalogueIndex {
        let out = try HRTFCatalog.shippedCatalogue().flatMap { try? load($0) } ?? empty()
        for id in ids where out.entry(id) == nil {
            try? out.add(id: id, rate: rate)
        }
        return out
    }

    public func add(id: String, rate: Double = 48000, sizes: Listener? = nil) throws {
        var h: OpaquePointer?
        if let radius = HRTFSphereVariant.radius(for: id) {
            try check(ms_hrtf_create_sphere(Float(radius), Float(rate), &h), "Building the sphere HRTF")
        } else if let url = HRTFCatalog.url(for: id) {
            try check(ms_hrtf_load(url.path, Float(rate), &h), "Loading the HRTF set")
        } else {
            throw LibraryError(status: MS_ERR_NOT_FOUND, context: "Finding the HRTF set \(id)")
        }
        defer { ms_hrtf_release(h) }
        lock.lock()
        defer { lock.unlock() }
        if var a = sizes?.c {
            try check(ms_hrtf_catalogue_add_set(handle, id, h, &a), "Describing the HRTF set")
        } else {
            try check(ms_hrtf_catalogue_add_set(handle, id, h, nil), "Describing the HRTF set")
        }
    }

    public func save(_ url: URL) throws {
        lock.lock()
        defer { lock.unlock() }
        try check(ms_hrtf_catalogue_save(handle, url.path), "Writing the HRTF catalogue")
    }

    public var count: Int {
        lock.lock()
        defer { lock.unlock() }
        return Int(ms_hrtf_catalogue_count(handle))
    }

    public var entries: [Entry] {
        lock.lock()
        defer { lock.unlock() }
        return (0..<ms_hrtf_catalogue_count(handle)).compactMap(entry(at:))
    }

    public func entry(_ id: String) -> Entry? {
        lock.lock()
        defer { lock.unlock() }
        var i: UInt32 = 0
        return ms_hrtf_catalogue_find(handle, id, &i) == MS_OK ? entry(at: i) : nil
    }

    /// Ids by closeness to the listener's sizes, with each one's distance in standard deviations (nil when nothing is shared).
    public func rank(_ listener: Listener?) -> [(id: String, distance: Double?)] {
        lock.lock()
        defer { lock.unlock() }
        let n = ms_hrtf_catalogue_count(handle)
        var order = [UInt32](repeating: 0, count: Int(n)), distance = [Float](repeating: -1, count: Int(n))
        var l = listener?.c ?? ms_hrtf_anthropometry()
        let written = listener == nil ? ms_hrtf_catalogue_rank(handle, nil, &order, &distance, n) : ms_hrtf_catalogue_rank(handle, &l, &order, &distance, n)
        return (0..<Int(written)).map { (id(at: order[$0]), distance[$0] >= 0 ? Double(distance[$0]) : nil) }
    }

    /// A tournament's field: the closest pool in size, then count heads as unlike each other as the catalogue allows.
    public func shortlist(_ listener: Listener?, pool: Int = 0, count: Int = HRTFTournament.fieldSize) -> [String] {
        lock.lock()
        defer { lock.unlock() }
        var out = [UInt32](repeating: 0, count: max(1, count))
        var l = listener?.c ?? ms_hrtf_anthropometry()
        let written = listener == nil
            ? ms_hrtf_catalogue_shortlist(handle, nil, UInt32(pool), UInt32(count), &out)
            : ms_hrtf_catalogue_shortlist(handle, &l, UInt32(pool), UInt32(count), &out)
        return out.prefix(Int(written)).map { id(at: $0) }
    }

    /// How differently two heads should sound, in just-noticeable steps; nil when either is missing.
    public func distance(_ a: String, _ b: String) -> Double? {
        lock.lock()
        defer { lock.unlock() }
        var i: UInt32 = 0, j: UInt32 = 0
        guard ms_hrtf_catalogue_find(handle, a, &i) == MS_OK, ms_hrtf_catalogue_find(handle, b, &j) == MS_OK else { return nil }
        return Double(ms_hrtf_catalogue_distance(handle, i, j))
    }

    // Callers hold the lock.
    private func entry(at index: UInt32) -> Entry? {
        var e = ms_hrtf_catalogue_entry()
        guard ms_hrtf_catalogue_get(handle, index, &e) == MS_OK else { return nil }
        let measured = e.anthropometry.head_width_m > 0
        return Entry(id: text(e.id), name: text(e.name), licence: text(e.licence),
                     headWidthMetres: Double(measured ? e.anthropometry.head_width_m : e.features.estimated_head_width_m), widthIsMeasured: measured,
                     itdMicroseconds: withUnsafeBytes(of: e.features.itd_us) { $0.bindMemory(to: Float.self).map(Double.init) },
                     notchHz: withUnsafeBytes(of: e.features.notch_hz) { $0.bindMemory(to: Float.self).map(Double.init) })
    }

    private func id(at index: UInt32) -> String {
        var e = ms_hrtf_catalogue_entry()
        _ = ms_hrtf_catalogue_get(handle, index, &e)
        return text(e.id)
    }

    private func text<T>(_ tuple: T) -> String {
        withUnsafeBytes(of: tuple) { raw in
            let bytes = raw.bindMemory(to: UInt8.self)
            return String(decoding: bytes.prefix { $0 != 0 }, as: UTF8.self)
        }
    }
}
