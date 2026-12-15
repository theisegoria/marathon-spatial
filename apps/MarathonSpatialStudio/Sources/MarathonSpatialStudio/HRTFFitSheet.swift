import AVFoundation
import StudioKit
import SwiftUI
#if MARATHON_SPATIAL_LINKED
import StudioRender
#endif

/// "Find My HRTF": an adaptive listening tournament. A field of up to six heads, the closest in size and then as unlike each other as
/// the catalogue allows, plays sounds from in front or behind and above or below; the listener says where. The sounds gather on the
/// heads still in the running until one wins with confidence, in about twenty sounds. The winner becomes the project's HRTF set and the
/// test is recorded beside it. Everything heard is rendered by the library.
struct HRTFFitSheet: View {
    @Binding var project: SpatialProject
    var sets: [HRTFSetInfo]
    @Environment(\.dismiss) private var dismiss

    private enum Phase { case setup, test, result }
    @State private var phase = Phase.setup
    @State private var tournament = HRTFTournament(candidates: [])
    @State private var field: [String] = []
    @State private var distances: [String: Double] = [:]
    @State private var depthCm: Double?
    @State private var pinnaCm: Double?
    @State private var player = AuditionPlayer()
    @State private var failure: String?
    @State private var played = false
    @State private var measuringWidth = false
    #if MARATHON_SPATIAL_LINKED
    @State private var catalogue: HRTFCatalogueIndex?
    #endif

    init(project: Binding<SpatialProject>, sets: [HRTFSetInfo]) {
        _project = project
        self.sets = sets
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 18) {
            HStack(alignment: .firstTextBaseline) {
                VStack(alignment: .leading, spacing: 4) {
                    Text("Find My HRTF").font(.title.bold())
                    Text(subtitle).foregroundStyle(.secondary)
                }
                Spacer()
                Button("Close") { dismiss() }.keyboardShortcut(.cancelAction)
            }
            switch phase {
            case .setup: setup
            case .test: test
            case .result: result
            }
            if let failure { Text(failure).font(.callout).foregroundStyle(.red) }
        }
        .padding(24)
        .frame(width: 560)
        .animation(.smooth, value: phase)
        .task { await prepare() }
        .onDisappear { player.stop() }
        .sheet(isPresented: $measuringWidth) {
            CameraWidthSheet { width in
                project.render.headWidthMetres = width
                refreshField()
            }
        }
    }

    private var subtitle: String {
        switch phase {
        case .setup: "Put on headphones and turn their own spatial mode off. Each sound comes from in front or behind, above or below: say where."
        case .test: "Listen, then say where the sound came from. Guess when unsure; the test allows for it."
        case .result: "The head you placed sounds with most surely."
        }
    }

    // MARK: Setup

    private var setup: some View {
        VStack(alignment: .leading, spacing: 16) {
            GroupBox {
                VStack(alignment: .leading, spacing: 10) {
                    LabeledContent("Head width") {
                        Text(project.render.headWidthMetres.map { String(format: "%.1f cm", $0 * 100) } ?? "Average (set in Listening Setup)")
                            .foregroundStyle(.secondary)
                    }
                    Button("Measure width from one calibrated camera frame…") { measuringWidth = true }
                    LabeledContent("Head depth") { size($depthCm, "forehead to the back of the head") }
                    LabeledContent("Ear height") { size($pinnaCm, "top of the ear to the lobe") }
                    Text("Optional, from a tape measure. Sizes pick the heads to start from; your ears decide.")
                        .font(.caption).foregroundStyle(.secondary)
                }
                .padding(4)
            } label: { Label("Your head", systemImage: "ruler") }

            GroupBox {
                VStack(alignment: .leading, spacing: 6) {
                    ForEach(Array(field.enumerated()), id: \.element) { position, id in
                        HStack(spacing: 10) {
                            Image(systemName: "\(position + 1).circle.fill").foregroundStyle(.tint)
                            Text(name(id))
                            Spacer()
                            if let d = distances[id] {
                                Text(d < 0.5 ? "Your size" : d < 1.5 ? "Close in size" : "Different size")
                                    .font(.caption).foregroundStyle(d < 1.5 ? AnyShapeStyle(.tint) : AnyShapeStyle(.secondary))
                            }
                        }
                        .accessibilityElement(children: .combine)
                    }
                    if field.isEmpty { Text("No heads to try.").foregroundStyle(.secondary) }
                }
                .padding(4)
            } label: { Label(field.count > 1 ? "\(field.count) heads to try" : "Heads to try", systemImage: "person.2.wave.2") }

            HStack {
                Text("About \(HRTFTournament.Settings().minTrials + 8) sounds, two minutes.").foregroundStyle(.secondary)
                Spacer()
                Button("Start", systemImage: "play.fill") { start() }
                    .buttonStyle(.glassProminent)
                    .controlSize(.large)
                    .keyboardShortcut(.defaultAction)
                    .disabled(field.count < 2)
            }
        }
        .onChange(of: depthCm) { refreshField() }
        .onChange(of: pinnaCm) { refreshField() }
    }

    private func size(_ value: Binding<Double?>, _ hint: String) -> some View {
        HStack(spacing: 4) {
            TextField(hint, value: value, format: .number.precision(.fractionLength(0...1)))
                .multilineTextAlignment(.trailing)
                .frame(width: 220)
            Text("cm").foregroundStyle(.secondary)
        }
    }

    // MARK: Test

    private var test: some View {
        VStack(spacing: 18) {
            roundHeader
            ProgressView(value: Double(tournament.answeredCount), total: Double(tournament.settings.maxTrials)) {
                Text("Sound \(tournament.answeredCount + 1)").monospacedDigit()
            } currentValueLabel: {
                Text("Stops when one head is clearly best, at most \(tournament.settings.maxTrials)")
            }
            Button(played ? "Play Again" : "Play", systemImage: played ? "arrow.counterclockwise" : "play.fill") { play() }
                .buttonStyle(.glassProminent)
                .controlSize(.large)
                .keyboardShortcut(.space, modifiers: [])
            pad
            Button("Back One") { tournament.undo(); played = false }
                .disabled(tournament.answeredCount == 0)
                .buttonStyle(.borderless)
        }
        .frame(maxWidth: .infinity)
    }

    private var roundHeader: some View {
        let running = Set(tournament.contenders)
        let (title, detail): (String, String) = switch tournament.round?.kind {
        case .meet?: ("Round 1: Meet the heads", "Every head plays once.")
        case .narrowing?: ("Round 2: Narrowing down", "\(running.count) heads still in the running.")
        case .final?: ("Final", "Two heads left.")
        case nil: ("", "")
        }
        return HStack(alignment: .center) {
            VStack(alignment: .leading, spacing: 2) {
                Text(title).font(.headline)
                Text(detail).font(.callout).foregroundStyle(.secondary)
            }
            Spacer()
            // One mark per head, unnamed so the standings cannot sway an answer.
            HStack(spacing: 6) {
                ForEach(tournament.candidates, id: \.self) { id in
                    Capsule()
                        .fill(running.contains(id) ? AnyShapeStyle(.tint) : AnyShapeStyle(.quaternary))
                        .frame(width: 18, height: 8)
                }
            }
            .accessibilityElement()
            .accessibilityLabel("\(running.count) of \(tournament.candidates.count) heads in the running")
        }
        .animation(.smooth, value: running)
    }

    /// Where the sound came from, as a side view: the listener faces left.
    private var pad: some View {
        Grid(horizontalSpacing: 12, verticalSpacing: 12) {
            GridRow {
                Color.clear.frame(width: 1, height: 1)
                Text("In front").font(.caption.weight(.semibold)).foregroundStyle(.secondary)
                Text("Behind").font(.caption.weight(.semibold)).foregroundStyle(.secondary)
            }
            GridRow {
                Text("Above").font(.caption.weight(.semibold)).foregroundStyle(.secondary).gridColumnAlignment(.trailing)
                answer(.front, .above, "arrow.up.left", "q")
                answer(.behind, .above, "arrow.up.right", "w")
            }
            GridRow {
                Text("Below").font(.caption.weight(.semibold)).foregroundStyle(.secondary)
                answer(.front, .below, "arrow.down.left", "a")
                answer(.behind, .below, "arrow.down.right", "s")
            }
        }
    }

    private func answer(_ side: HRTFTournament.Side, _ height: HRTFTournament.Height, _ symbol: String, _ key: Character) -> some View {
        Button {
            tournament.answer(.init(side, height))
            played = false
            if tournament.isFinished { finish() } else { play() }
        } label: {
            VStack(spacing: 4) {
                Image(systemName: symbol).font(.title2)
                Text("\(side == .front ? "In front" : "Behind"), \(height.rawValue)").font(.callout)
                Text(String(key).uppercased()).font(.caption2.monospaced()).foregroundStyle(.tertiary)
            }
            .frame(width: 150, height: 72)
        }
        .buttonStyle(.glass)
        .keyboardShortcut(KeyEquivalent(key), modifiers: [])
        .disabled(!played)
        .help(played ? "Press \(String(key).uppercased())" : "Play the sound first")
    }

    // MARK: Result

    private var result: some View {
        VStack(alignment: .leading, spacing: 16) {
            if let winner = tournament.winner, let confidence = tournament.confidence {
                HStack(spacing: 18) {
                    Gauge(value: confidence) {
                        Text("Sure")
                    } currentValueLabel: {
                        Text(confidence, format: .percent.precision(.fractionLength(0))).monospacedDigit()
                    }
                    .gaugeStyle(.accessoryCircularCapacity)
                    .tint(confidence >= 0.8 ? Color.accentColor : confidence >= 0.5 ? .orange : .secondary)
                    .scaleEffect(1.3)
                    .frame(width: 64, height: 64)
                    VStack(alignment: .leading, spacing: 4) {
                        Text(name(winner)).font(.title2.bold())
                        Text(verdict(confidence)).foregroundStyle(.secondary)
                        Text("\(tournament.answeredCount) sounds").font(.caption).foregroundStyle(.tertiary)
                    }
                }
                .padding(.vertical, 4)
            }
            VStack(spacing: 8) {
                ForEach(tournament.standings) { s in
                    HStack {
                        Text(name(s.set)).fontWeight(s.set == tournament.winner ? .semibold : .regular)
                        Spacer()
                        Gauge(value: s.accuracy) {}
                            .gaugeStyle(.accessoryLinearCapacity)
                            .frame(width: 140)
                            .tint(s.set == tournament.winner ? Color.accentColor : .secondary)
                        Text("\(s.cuesRight) of \(2 * s.asked)").monospacedDigit().foregroundStyle(.secondary).frame(width: 60, alignment: .trailing)
                        Text(s.probability, format: .percent.precision(.fractionLength(0))).monospacedDigit().frame(width: 44, alignment: .trailing)
                    }
                    .accessibilityElement(children: .combine)
                }
                HStack {
                    Spacer()
                    Text("cues right, chance of being best").font(.caption).foregroundStyle(.tertiary)
                }
            }
            HStack {
                Button("Test Again") { start() }
                Spacer()
                if let winner = tournament.winner {
                    Button("Use \(name(winner))") {
                        project.render.hrtfSet = winner
                        project.render.hrtfFit = tournament.record(date: Date())
                        dismiss()
                    }
                    .buttonStyle(.glassProminent)
                    .keyboardShortcut(.defaultAction)
                }
            }
        }
    }

    private func verdict(_ confidence: Double) -> String {
        confidence >= 0.8 ? "A clear winner: this head suits you best of those tried."
            : confidence >= 0.5 ? "Likely the best of these. Test again to be surer."
            : "No head stood out. Keep the one you know, or test again."
    }

    // MARK: Flow

    private func name(_ id: String) -> String {
        if let s = sets.first(where: { $0.id == id }) { return s.name }
        if let r = HRTFSphereVariant.radius(for: id) { return String(format: "Sphere, %.1f cm", 2 * r * 100) }
        return id
    }

    private var listenerSizes: (width: Double?, depth: Double?, pinna: Double?) {
        (project.render.headWidthMetres, depthCm.map { $0 / 100 }, pinnaCm.map { $0 / 100 })
    }

    private func prepare() async {
        #if MARATHON_SPATIAL_LINKED
        let ids = sets.map(\.id)
        catalogue = try? await Task.detached(priority: .userInitiated) { try HRTFCatalogueIndex.build(ids: ids) }.value
        #endif
        refreshField()
    }

    private func refreshField() {
        #if MARATHON_SPATIAL_LINKED
        if let catalogue {
            let s = listenerSizes
            let listener = HRTFCatalogueIndex.Listener(headWidthMetres: s.width, headDepthMetres: s.depth, pinnaHeightMetres: s.pinna)
            let known = s.width != nil || s.depth != nil || s.pinna != nil
            let available = Set(sets.map(\.id))
            field = catalogue.shortlist(known ? listener : nil).filter(available.contains)
            distances = Dictionary(catalogue.rank(listener).compactMap { r in r.distance.map { (r.id, $0) } }, uniquingKeysWith: { a, _ in a })
            if field.count >= 2 { return }
        }
        #endif
        field = Array(sets.map(\.id).prefix(HRTFTournament.fieldSize))
    }

    private func start() {
        tournament = HRTFTournament(candidates: field, anthropometricDistances: field.map { distances[$0] }, seed: UInt64.random(in: 1...UInt64.max))
        played = false
        failure = nil
        phase = tournament.isFinished ? .result : .test
        if phase == .test { play() }
    }

    private func finish() {
        player.stop()
        phase = .result
    }

    private func play() {
        guard let trial = tournament.current else { return }
        #if MARATHON_SPATIAL_LINKED
        do {
            let samples = try HRTFAudition.render(set: trial.set, azimuthDegrees: trial.azimuthDegrees, elevationDegrees: trial.elevationDegrees,
                                                  headWidth: project.render.headWidthMetres)
            try player.play(stereo: samples, rate: 48000)
            played = true
            failure = nil
        } catch {
            failure = error.localizedDescription
        }
        #else
        failure = "This build is not linked to the library, so it cannot render the test sounds."
        #endif
    }
}

/// Plays one rendered buffer at a time through the default output. The app's own window plays it only when the listener asks.
@MainActor
final class AuditionPlayer {
    private let engine = AVAudioEngine()
    private let node = AVAudioPlayerNode()
    private var attached = false

    func play(stereo: [Float], rate: Double) throws {
        guard let format = AVAudioFormat(standardFormatWithSampleRate: rate, channels: 2),
              let buffer = AVAudioPCMBuffer(pcmFormat: format, frameCapacity: AVAudioFrameCount(stereo.count / 2)) else { return }
        buffer.frameLength = buffer.frameCapacity
        if let channels = buffer.floatChannelData {
            for n in 0..<Int(buffer.frameLength) {
                channels[0][n] = stereo[2 * n]
                channels[1][n] = stereo[2 * n + 1]
            }
        }
        if !attached {
            engine.attach(node)
            try engine.connectNode(node, to: engine.mainMixerNode, format: format)
            attached = true
        }
        if !engine.isRunning { try engine.start() }
        node.stop()
        node.scheduleBuffer(buffer, at: nil, options: [])
        try node.playAudio()
    }

    func stop() {
        node.stop()
        engine.stop()
    }
}
