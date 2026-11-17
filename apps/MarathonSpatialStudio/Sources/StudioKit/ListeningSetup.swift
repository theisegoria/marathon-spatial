import Foundation

/// What the listener hears the project on, in the words the Listening Setup Assistant uses.
public enum ListeningDevice: String, Hashable, Sendable, CaseIterable, Identifiable {
    case headphones, speakers, speakers3D, airPods
    public var id: String { rawValue }

    public var title: String {
        switch self {
        case .headphones: "Headphones"
        case .speakers: "Speakers"
        case .speakers3D: "3D Speakers"
        case .airPods: "AirPods"
        }
    }

    public var symbol: String {
        switch self {
        case .headphones: "headphones"
        case .speakers: "hifispeaker.2"
        case .speakers3D: "person.and.background.dotted"
        case .airPods: "airpods.pro"
        }
    }

    public var summary: String {
        switch self {
        case .headphones: "Any wired or wireless headphones. Sounds come from all around you."
        case .speakers: "Plain left and right, from your Mac or desk speakers."
        case .speakers3D: "Two speakers in front of you, tuned so sounds seem to come from all around."
        case .airPods: "Apple's own spatial audio, with head tracking on AirPods that have it."
        }
    }

    /// The project's output for this device.
    public var output: OutputMode {
        switch self {
        case .headphones: .binaural
        case .speakers: .stereo
        case .speakers3D: .speakers3D
        case .airPods: .appleSpatial
        }
    }

    public init(output: OutputMode) {
        switch output {
        case .binaural: self = .headphones
        case .stereo: self = .speakers
        case .speakers3D: self = .speakers3D
        case .appleSpatial: self = .airPods
        }
    }
}

/// Where a pair of 3D speakers sits, which fixes their angle and distance for the crosstalk canceller.
public enum SpeakerPlacement: String, Hashable, Sendable, CaseIterable, Identifiable {
    case laptop, desk
    public var id: String { rawValue }

    public var title: String {
        switch self {
        case .laptop: "Laptop speakers"
        case .desk: "Desk speakers"
        }
    }

    public var symbol: String {
        switch self {
        case .laptop: "laptopcomputer"
        case .desk: "hifispeaker.2.fill"
        }
    }

    public var summary: String {
        switch self {
        case .laptop: "Built into a MacBook, close and narrow."
        case .desk: "A pair either side of your screen."
        }
    }

    /// Each speaker's angle off centre, as the listener sees it.
    public var spanDegrees: Double { self == .laptop ? 10 : 30 }
    /// From the listener's head to each speaker.
    public var distanceMetres: Double { self == .laptop ? 0.5 : 0.8 }

    public init(crosstalk: CrosstalkSettings) {
        self = crosstalk.spanDegrees >= 20 ? .desk : .laptop
    }
}

/// The pages of the Listening Setup Assistant.
public enum ListeningSetupStep: String, Hashable, Sendable, CaseIterable, Identifiable {
    case device, headWidth, extras, summary
    public var id: String { rawValue }
}

/// The choices made in the Listening Setup Assistant, before they are written to a project.
public struct ListeningSetup: Hashable, Sendable {
    public static let headWidthRange = 0.12...0.18
    public static let averageHeadWidth = 0.15
    public static let seatRange = -0.4...0.4

    public var device: ListeningDevice
    /// For 3D speakers.
    public var placement: SpeakerPlacement
    /// Ear to ear; nil is an average head.
    public var headWidthMetres: Double?
    /// For 3D speakers: metres to the right of the speakers' centre line.
    public var seatOffsetMetres: Double
    /// Open Find My HRTF once the assistant closes.
    public var findHRTF: Bool

    public init(device: ListeningDevice = .headphones, placement: SpeakerPlacement = .laptop, headWidthMetres: Double? = nil,
                seatOffsetMetres: Double = 0, findHRTF: Bool = false) {
        self.device = device
        self.placement = placement
        self.headWidthMetres = headWidthMetres
        self.seatOffsetMetres = seatOffsetMetres
        self.findHRTF = findHRTF
    }

    /// Starts from what the project already has.
    public init(render: RenderSettings) {
        self.init(device: ListeningDevice(output: render.output),
                  placement: SpeakerPlacement(crosstalk: render.crosstalkSettings),
                  headWidthMetres: render.headWidthMetres,
                  seatOffsetMetres: render.crosstalkSettings.seatOffsetMetres ?? 0)
    }

    /// Head width and the personal extras only matter when the project's own binaural render reaches the ears.
    public var steps: [ListeningSetupStep] {
        device.output.isBinaural ? [.device, .headWidth, .extras, .summary] : [.device, .summary]
    }

    /// Writes the choices into the render settings. Settings the chosen device does not use are left as they were.
    public func apply(to render: inout RenderSettings) {
        render.output = device.output
        guard device.output.isBinaural else { return }
        render.headWidthMetres = headWidthMetres.map { min(Self.headWidthRange.upperBound, max(Self.headWidthRange.lowerBound, $0)) }
        if device == .speakers3D {
            var crosstalk = render.crosstalkSettings
            crosstalk.spanDegrees = placement.spanDegrees
            crosstalk.distanceMetres = placement.distanceMetres
            let seat = min(Self.seatRange.upperBound, max(Self.seatRange.lowerBound, seatOffsetMetres))
            crosstalk.seatOffsetMetres = abs(seat) < 0.005 ? nil : seat
            render.crosstalk = crosstalk
        }
    }

    /// Whether Find My HRTF will open: only for the project's own binaural render.
    public var opensHRTFFit: Bool { findHRTF && device.output.isBinaural }

    /// Plain sentences for the summary page.
    public var summaryLines: [String] {
        let named = device == .speakers3D || device == .airPods ? device.title : device.title.lowercased()
        var lines = ["You're listening on \(named)."]
        if device == .speakers3D {
            lines.append("\(placement.title): \(Int(placement.spanDegrees))° either side, \(placement.distanceMetres.formatted(.number.precision(.fractionLength(1)))) m away.")
            if abs(seatOffsetMetres) >= 0.005 {
                let cm = Int((abs(seatOffsetMetres) * 100).rounded())
                lines.append("You sit \(cm) cm to the \(seatOffsetMetres < 0 ? "left" : "right") of centre.")
            } else {
                lines.append("You sit in the middle.")
            }
        }
        if device.output.isBinaural {
            if let w = headWidthMetres {
                lines.append("Your head is \(Int((w * 100).rounded())) cm ear to ear.")
            } else {
                lines.append("Your head is taken to be average width.")
            }
            if findHRTF { lines.append("Find My HRTF opens next, to pick the ears that suit you best.") }
        }
        if device == .speakers { lines.append("Sounds stay between the two speakers, as in any stereo mix.") }
        if device == .airPods { lines.append("Apple's spatial audio does the rest, with its own head tracking.") }
        return lines
    }
}
