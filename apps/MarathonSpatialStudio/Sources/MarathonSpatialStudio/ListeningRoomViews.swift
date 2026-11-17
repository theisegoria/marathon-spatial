import StudioKit
import SwiftUI
import UniformTypeIdentifiers
#if MARATHON_SPATIAL_LINKED
import StudioRender
#endif

/// Headphones: which room the room floor matches. Default is the plain floor at its level; a typical room or a recording of the
/// listener's own replaces the level with that room's decay, direct-to-reverberant ratio and tone.
struct YourRoomRow: View {
    @Binding var render: RenderSettings
    var headTracked: Bool
    @State private var importing = false
    @State private var loading = false
    @State private var note: String?

    private var selection: Binding<ListeningRoomKind?> {
        Binding(get: { render.listeningRoom?.kind }, set: { kind in
            note = nil
            switch kind {
            case nil: render.listeningRoom = nil
            case .recording?: if render.listeningRoom?.recording == nil { importing = true }
            case let k?: render.listeningRoom = ListeningRoom(k)
            }
        })
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 6) {
            LabeledContent("Your room") {
                HStack(spacing: 6) {
                    Picker("Your room", selection: selection) {
                        Label("Default", systemImage: "circle.dashed").tag(ListeningRoomKind?.none)
                        Divider()
                        ForEach(ListeningRoomKind.presets) { kind in
                            Label(kind.title, systemImage: kind.symbol).tag(Optional(kind))
                        }
                        if let recording = render.listeningRoom?.recording {
                            Divider()
                            Label(recording.name, systemImage: ListeningRoomKind.recording.symbol).tag(Optional(ListeningRoomKind.recording))
                        }
                    }
                    .labelsHidden()
                    .fixedSize()
                    Button("Load Room Recording…", systemImage: "waveform.badge.plus") { importing = true }
                        .labelStyle(.iconOnly)
                        .buttonStyle(.borderless)
                        .disabled(loading)
                        .help("Load an impulse response recorded where you listen (a WAV or AIFF of a clap, balloon pop or sweep, deconvolved)")
                }
            }
            .help("Sound comes out of your head most easily when the rendered room sounds like the one you are sitting in")
            Text(note ?? caption).font(.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
            if let recording = render.listeningRoom?.recording, render.listeningRoom?.kind == .recording {
                RoomRecordingCard(fit: recording) { render.listeningRoom = nil }
            }
        }
        .fileImporter(isPresented: $importing, allowedContentTypes: [.audio]) { result in
            guard case .success(let url) = result else { return }
            load(url)
        }
    }

    private var caption: String {
        guard let room = render.listeningRoom else {
            return "The plain floor at the level below. Pick the room you are listening in to match it."
        }
        let tracking = headTracked ? " With head tracking on, the floor is a little drier: your head's movement already places the sound."
                                   : ""
        return room.kind.summary + tracking
    }

    private func load(_ url: URL) {
        loading = true
        let name = url.deletingPathExtension().lastPathComponent
        Task {
            defer { loading = false }
            do {
                let fit = try await Task.detached(priority: .userInitiated) {
                    let scoped = url.startAccessingSecurityScopedResource()
                    defer { if scoped { url.stopAccessingSecurityScopedResource() } }
                    let (samples, rate) = try RoomRecordingFile.readMono(url)
                    return try RoomFitBridge.fit(samples: samples, rate: rate, name: name)
                }.value
                note = nil
                render.listeningRoom = ListeningRoom(recording: fit)
            } catch {
                note = error.localizedDescription
            }
        }
    }
}

/// What the library measured in the listener's recording, in a small card like the loudness meter's.
private struct RoomRecordingCard: View {
    var fit: RoomRecordingFit
    var remove: () -> Void

    var body: some View {
        VStack(alignment: .leading, spacing: 6) {
            HStack(alignment: .firstTextBaseline) {
                Label(fit.name, systemImage: "mic").font(.caption.weight(.medium)).lineLimit(1)
                Spacer()
                Button("Remove", systemImage: "xmark.circle.fill", action: remove)
                    .labelStyle(.iconOnly)
                    .buttonStyle(.borderless)
                    .help("Forget this recording and go back to Default")
            }
            HStack(spacing: 0) {
                figure(String(format: "%.2f s", fit.rt60Seconds), "RT60", help: rt60Help)
                figure(String(format: "%+.1f dB", fit.drrDB), "Direct / reverb",
                       help: "How much louder the sound straight from the source is than the room's echoes, at where you sat")
                figure(String(format: "%.0f %%", fit.brightness * 100), "Brightness",
                       help: "How long the highs ring against the mids: under 100 % is a room whose top dies away first (\(fit.brightnessWord))")
            }
        }
        .padding(10)
        .background(Color.secondary.opacity(0.08), in: .rect(cornerRadius: 10))
        .accessibilityElement(children: .combine)
    }

    private var rt60Help: String {
        var parts = ["How long the room takes to fall 60 dB"]
        if fit.t30Seconds > 0 { parts.append(String(format: "T30 %.2f s", fit.t30Seconds)) }
        if fit.t20Seconds > 0 { parts.append(String(format: "T20 %.2f s", fit.t20Seconds)) }
        if fit.edtSeconds > 0 { parts.append(String(format: "early decay %.2f s", fit.edtSeconds)) }
        return parts.joined(separator: "; ")
    }

    private func figure(_ value: String, _ name: String, help: String) -> some View {
        VStack(alignment: .leading, spacing: 0) {
            Text(value).font(.system(.callout, design: .rounded).weight(.semibold).monospacedDigit())
            Text(name).font(.caption2).foregroundStyle(.secondary)
        }
        .frame(maxWidth: .infinity, alignment: .leading)
        .help(help)
    }
}

/// Headphone head tracking's prediction switch and its live motion-to-sound latency.
struct HeadTrackingLatencyRows: View {
    @Binding var render: RenderSettings
    var session: ProjectSession

    var body: some View {
        Toggle("Predict head movement", isOn: $render.headPredictionEnabled)
            .disabled(!session.outputIsHeadphones)
            .help("Turns the sound field ahead to where your head will be when the sound reaches your ears, hiding the delay")
        if session.headTracking {
            let reading = session.headLatency ?? HeadLatencyReadout()
            LabeledContent("Latency") {
                HStack(spacing: 6) {
                    if reading.hasData {
                        Image(systemName: reading.isImperceptible ? "checkmark.circle.fill" : "exclamationmark.triangle.fill")
                            .foregroundStyle(reading.isImperceptible ? Color.green : Color.orange)
                            .accessibilityHidden(true)
                    }
                    Text(reading.summary).monospacedDigit().contentTransition(.numericText())
                }
            }
            .help(HeadLatencyReadout.explanation)
            .accessibilityValue(reading.hasData ? "\(reading.summary). \(reading.verdict)" : reading.verdict)
            Text(reading.hasData ? "\(reading.verdict). " + HeadLatencyReadout.explanation : reading.verdict)
                .font(.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
        }
    }
}

/// The library's impulse-response fit, available whether or not this build links the library.
enum RoomFitBridge {
    struct Unlinked: LocalizedError {
        var errorDescription: String? { "This build has no Marathon Spatial library, so it cannot read a room recording." }
    }

    static func fit(samples: [Float], rate: Double, name: String) throws -> RoomRecordingFit {
        #if MARATHON_SPATIAL_LINKED
        try RoomMatch.fit(samples: samples, rate: rate, name: name)
        #else
        throw Unlinked()
        #endif
    }
}
