import AppKit
import StudioKit
import SwiftUI
import UniformTypeIdentifiers
#if MARATHON_SPATIAL_LINKED
import StudioRender
#endif

/// What the hands feel: the project's sound, rendered offline and turned into vibration for a controller's two grips.
struct HapticsWorkspace: View {
    @Binding var project: SpatialProject
    @Bindable var session: ProjectSession
    /// The rendered sound is kept, so moving a slider converts again without rendering again.
    @State private var stereo: [Float] = []
    @State private var take: HapticTake?
    @State private var padSpeaker: [Float] = []
    @State private var feel = ControllerFeel()
    #if MARATHON_TACTILE
    @State private var pad = PadFeel()
    #endif
    @State private var rendering = false
    @State private var failure: String?
    @State private var task: Task<Void, Never>?

    private nonisolated static let sampleRate = 48000.0
    private nonisolated static let longest = 12.0
    private var settings: HapticSettings { project.haptics ?? HapticSettings() }
    private var settingsBinding: Binding<HapticSettings> {
        Binding(get: { project.haptics ?? HapticSettings() }, set: { project.haptics = $0 })
    }
    private var seconds: Double { min(Self.longest, max(1, project.timelineSeconds)) }

    var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 18) {
                header
                #if MARATHON_SPATIAL_LINKED
                lanes
                controls
                #else
                ContentUnavailableView("Haptics need the library", systemImage: "gamecontroller",
                                       description: Text("This build is not linked to Marathon Spatial, so it cannot render or convert sound."))
                #endif
            }
            .padding(24)
            .frame(maxWidth: 980, alignment: .leading)
            .frame(maxWidth: .infinity)
        }
        .onChange(of: settings) { reconvert() }
        .onDisappear {
            task?.cancel()
            feel.stop()
            #if MARATHON_TACTILE
            pad.stop()
            #endif
        }
    }

    private var header: some View {
        HStack(alignment: .firstTextBaseline, spacing: 16) {
            VStack(alignment: .leading, spacing: 4) {
                Text("Haptics").font(.largeTitle.bold())
                Text("The first \(Int(seconds)) seconds of this project, as a controller's left and right grips would feel them.")
                    .foregroundStyle(.secondary)
            }
            Spacer()
            #if MARATHON_SPATIAL_LINKED
            GlassEffectContainer(spacing: 10) {
                HStack(spacing: 10) {
                    Button(rendering ? "Rendering" : (take == nil ? "Feel This Project" : "Render Again"), systemImage: "waveform.badge.magnifyingglass") { render() }
                        .buttonStyle(.glassProminent)
                        .disabled(rendering)
                        .help("Render the project and convert its sound to vibration. Nothing is played.")
                    Menu {
                        #if MARATHON_TACTILE
                        Button("Exact, through the DualSense adaptor") {
                            guard let take else { return }
                            Task { do { try await pad.play(take) } catch { session.alert = error.localizedDescription } }
                        }
                        .help("Streams this vibration to a DualSense's voice coils at 3 kHz over Bluetooth, as the game does")
                        #endif
                        Button("Approximate, through Core Haptics") {
                            guard let take else { return }
                            do { try feel.play(take) } catch { session.alert = error.localizedDescription }
                        }
                        .help("Any controller with haptics; Core Haptics renders the pattern its own way")
                    } label: {
                        Label("Feel on Controller", systemImage: "gamecontroller.fill")
                    }
                    .menuStyle(.button)
                    .buttonStyle(.glass)
                    .fixedSize()
                    .disabled(take == nil)
                    Menu {
                        Button("Vibration as WAV…") { export() }
                            .help("Left hand on channel 1, right hand on channel 2")
                        Button("Pattern as AHAP…") { exportPattern() }
                            .help("An editable Core Haptics pattern: the level and pitch as curves, a transient at each hit")
                    } label: {
                        Label("Export", systemImage: "square.and.arrow.up")
                    }
                    .menuStyle(.button)
                    .buttonStyle(.glass)
                    .fixedSize()
                    .disabled(take == nil)
                }
            }
            #endif
        }
    }

    @ViewBuilder private var lanes: some View {
        VStack(alignment: .leading, spacing: 10) {
            if let take {
                let hits = HapticPattern.analyse(take).transients.map { $0.time / max(take.seconds, 1e-9) }
                HapticLane(title: "Sound", symbol: "waveform", samples: take.sound, tint: .secondary, hits: [])
                if !padSpeaker.isEmpty {
                    HapticLane(title: "Pad speaker", symbol: "speaker.wave.1", samples: padSpeaker, tint: .indigo, hits: [])
                        .help("What the controller's small speaker would play of this sound: no deep bass, its harmonics instead")
                }
                HapticLane(title: "Left hand", symbol: "l.joystick", samples: take.left, tint: .teal, hits: hits)
                HapticLane(title: "Right hand", symbol: "r.joystick", samples: take.right, tint: .orange, hits: hits)
                HStack(spacing: 22) {
                    stat("Hits found", "\(take.onsets)")
                        .help("Onsets the converter turned into bursts; the marks on the hand lanes show where")
                    stat("Strongest moment", take.peak.formatted(.percent.precision(.fractionLength(0))))
                    stat("Balance", balanceText(take.balance))
                    stat("Length", "\(take.seconds.formatted(.number.precision(.fractionLength(1)))) s")
                }
                .padding(.top, 2)
            } else if rendering {
                ProgressView("Rendering the project").frame(maxWidth: .infinity, minHeight: 220)
            } else {
                ContentUnavailableView {
                    Label("Nothing rendered yet", systemImage: "hand.raised.fingers.spread")
                } description: {
                    Text(failure ?? "Feel This Project renders the scene silently and shows what each hand would feel.")
                }
                .frame(maxWidth: .infinity, minHeight: 220)
            }
        }
        .padding(16)
        .glassPanel()
    }

    private var controls: some View {
        let s = settingsBinding
        return VStack(alignment: .leading, spacing: 14) {
            HStack(alignment: .firstTextBaseline, spacing: 12) {
                Picker("Character", selection: s.character) {
                    ForEach(HapticCharacter.allCases) { Text($0.title).tag($0) }
                }
                .fixedSize()
                Text(settings.character.summary).foregroundStyle(.secondary)
                Spacer()
                Button("Reset") { project.haptics = HapticSettings() }
                    .disabled(settings == HapticSettings())
            }
            Grid(alignment: .leading, horizontalSpacing: 14, verticalSpacing: 10) {
                slider("Strength", "Overall level into the grips", s.strength, 0...2)
                slider("Low end", "Rumble and thump, felt as they are", s.lowEnd, 0...2)
                slider("Buzz", "Brighter sound, felt as a tone that follows its pitch and decay", s.buzz, 0...2)
                slider("Hits", "A short burst at each onset", s.hits, 0...2)
                slider("Left and right", "How far a sound to one side leans into that hand", s.spread, 0...3)
            }
        }
        .padding(16)
        .glassPanel()
    }

    private func slider(_ title: String, _ help: String, _ value: Binding<Double>, _ range: ClosedRange<Double>) -> some View {
        GridRow {
            Text(title).gridColumnAlignment(.trailing)
            Slider(value: value, in: range).frame(minWidth: 220)
            Text(value.wrappedValue, format: .number.precision(.fractionLength(2))).monospacedDigit().foregroundStyle(.secondary)
            Text(help).font(.callout).foregroundStyle(.secondary)
        }
        .accessibilityElement(children: .combine)
    }

    private func stat(_ title: String, _ value: String) -> some View {
        VStack(alignment: .leading, spacing: 1) {
            Text(title).font(.caption).foregroundStyle(.secondary)
            Text(value).font(.title3.monospacedDigit())
        }
        .accessibilityElement(children: .combine)
    }

    private func balanceText(_ balance: Double) -> String {
        if abs(balance) < 0.05 { return "Even" }
        return "\(Int((abs(balance) * 100).rounded())) % \(balance < 0 ? "left" : "right")"
    }

    private func render() {
        #if MARATHON_SPATIAL_LINKED
        task?.cancel()
        rendering = true
        failure = nil
        var binaural = project
        binaural.render.output = .binaural  // left and right ears, so balance means direction
        let snapshot = binaural
        let duration = seconds, settings = settings
        task = Task {
            do {
                let configuration = try await ProjectCompiler.configuration(project: snapshot, store: .shared, sampleRate: Self.sampleRate)
                let request = RenderRequest(startSeconds: 0, durationSeconds: duration, blockFrames: 1024,
                                            frame: { ProjectCompiler.frame(project: snapshot, time: $0) },
                                            strikes: snapshot.strikes.filter { $0.timeSeconds < duration }.sorted { $0.timeSeconds < $1.timeSeconds })
                let result = try await Task.detached(priority: .userInitiated) {
                    let stereo = try HapticRender.renderStereo(configuration, request)
                    let take = try HapticRender.convert(stereo: stereo, sampleRate: Self.sampleRate, settings: settings)
                    return (stereo, take, try HapticRender.controllerSpeaker(take.sound, sampleRate: Self.sampleRate))
                }.value
                try Task.checkCancellation()
                (stereo, take, padSpeaker) = result
            } catch is CancellationError {
            } catch {
                failure = error.localizedDescription
                take = nil
            }
            rendering = false
        }
        #endif
    }

    private func reconvert() {
        #if MARATHON_SPATIAL_LINKED
        guard !stereo.isEmpty, !rendering else { return }
        let stereo = stereo, settings = settings
        task?.cancel()
        task = Task {
            let converted = await Task.detached(priority: .userInitiated) {
                try? HapticRender.convert(stereo: stereo, sampleRate: Self.sampleRate, settings: settings)
            }.value
            if !Task.isCancelled, let converted { take = converted }
        }
        #endif
    }

    private func exportPattern() {
        guard let take else { return }
        let panel = NSSavePanel()
        panel.allowedContentTypes = [UTType(filenameExtension: "ahap") ?? .json]
        panel.nameFieldStringValue = "Marathon Spatial haptics.ahap"
        guard panel.runModal() == .OK, let url = panel.url else { return }
        do { try HapticPattern.ahapData(take).write(to: url, options: .atomic) } catch { session.alert = error.localizedDescription }
    }

    private func export() {
        guard let take else { return }
        let panel = NSSavePanel()
        panel.allowedContentTypes = [.wav]
        panel.nameFieldStringValue = "Marathon Spatial haptics.wav"
        guard panel.runModal() == .OK, let url = panel.url else { return }
        do {
            let writer = try WAVWriter(url: url, format: .float32, sampleRate: Int(take.sampleRate), channels: 2)
            var interleaved = [Float](repeating: 0, count: take.left.count * 2)
            for i in take.left.indices {
                interleaved[2 * i] = take.left[i]
                interleaved[2 * i + 1] = take.right[i]
            }
            try interleaved.withUnsafeBufferPointer { try writer.append($0) }
            _ = try writer.finish()
        } catch {
            session.alert = error.localizedDescription
        }
    }
}

/// One signal over time, mirrored about its centre line.
private struct HapticLane: View {
    var title: String
    var symbol: String
    var samples: [Float]
    var tint: Color
    /// Where hits were found, as fractions of the lane's length.
    var hits: [Double]

    var body: some View {
        HStack(spacing: 12) {
            Label(title, systemImage: symbol)
                .frame(width: 118, alignment: .leading)
            Canvas { context, size in
                let buckets = max(1, Int(size.width / 2))
                let peaks = HapticTake.overview(samples, buckets: buckets)
                let mid = size.height / 2
                context.fill(Path(CGRect(x: 0, y: mid - 0.5, width: size.width, height: 1)), with: .color(.secondary.opacity(0.35)))
                var shape = Path()
                for (i, peak) in peaks.enumerated() {
                    let h = max(1, CGFloat(min(1, peak)) * size.height)
                    shape.addRoundedRect(in: CGRect(x: CGFloat(i) * 2, y: mid - h / 2, width: 1.4, height: h), cornerSize: CGSize(width: 0.7, height: 0.7))
                }
                context.fill(shape, with: .color(tint))
                for hit in hits {
                    let x = CGFloat(hit) * size.width
                    context.fill(Path(CGRect(x: x - 0.75, y: 0, width: 1.5, height: size.height)), with: .color(.primary.opacity(0.55)))
                    context.fill(Path(ellipseIn: CGRect(x: x - 2.5, y: 1, width: 5, height: 5)), with: .color(.primary.opacity(0.8)))
                }
            }
            .frame(height: 64)
            .background(.quaternary.opacity(0.5), in: .rect(cornerRadius: 8))
            .accessibilityHidden(true)
        }
        .accessibilityElement(children: .combine)
    }
}
