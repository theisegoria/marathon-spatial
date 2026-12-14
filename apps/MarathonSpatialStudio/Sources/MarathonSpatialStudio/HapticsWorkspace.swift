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
    #if STUDIO_TACTILE
    @State private var pad = PadFeel()
    #endif
    @State private var rendering = false
    @State private var failure: String?
    @State private var task: Task<Void, Never>?
    /// The take's analysis: its level and pitch per frame and the hits it found, before the project's hit edits.
    @State private var analysis: HapticPattern.Analysis?
    /// The selected hit's time, matched to hits within HapticHitEdits.tolerance.
    @State private var selectedHit: Double?
    /// A hit's values while its slider is held, so one drag is one undo step.
    @State private var hitDraft: HapticHit?
    @State private var hitSliding = false
    @Environment(\.undoManager) private var undoManager

    private nonisolated static let sampleRate = 48000.0
    private nonisolated static let longest = 12.0
    private var settings: HapticFeelSettings { project.haptics ?? HapticFeelSettings() }
    private var settingsBinding: Binding<HapticFeelSettings> {
        Binding(get: { project.haptics ?? HapticFeelSettings() }, set: { project.haptics = $0 })
    }
    private var seconds: Double { min(Self.longest, max(1, project.timelineSeconds)) }
    /// What the bass handoff reads from the project's output; a change converts again.
    private var handoffContext: String {
        let r = project.render
        return "\(r.hapticOutputKind.rawValue) \(r.virtualBass ?? 0) \(r.virtualBassCutoffHz ?? 0) \(r.speakerCalibration?.lowCutoffHz ?? 0) "
            + "\(r.speakerCalibration?.applies(to: r.output) ?? false)"
    }

    var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 18) {
                header
                #if MARATHON_SPATIAL_LINKED
                lanes
                controls
                GameHostPanel(settings: settingsBinding, output: $project.render.output, sound: take?.sound ?? [],
                              sampleRate: Self.sampleRate, renderProject: { render() },
                              alert: { session.alert = $0 }, exported: { session.sounds.play(.exportComplete) })
                #else
                ContentUnavailableView("Haptics need the library", systemImage: "gamecontroller",
                                       description: Text("This build is not linked to Marathon Spatial, so it cannot render or convert sound."))
                #endif
            }
            .padding(24)
            .frame(maxWidth: 980, alignment: .leading)
            .frame(maxWidth: .infinity)
        }
        // A scroll view asks for its content's whole height, which with the game panel exceeds a laptop screen; the window
        // takes its height from the screen, as the inspector column does (WindowSizeTests).
        .frame(minHeight: 0, idealHeight: InspectorView.idealHeight, maxHeight: .infinity)
        .onChange(of: settings.conversion) { reconvert() }
        .onChange(of: handoffContext) { if settings.bassHandoff != nil { reconvert() } }
        .onDisappear {
            task?.cancel()
            feel.stop()
            #if STUDIO_TACTILE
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
                        #if STUDIO_TACTILE
                        Button("Exact, through the DualSense adaptor") {
                            guard let take else { return }
                            Task { do { try await pad.play(take) } catch { session.alert = error.localizedDescription } }
                        }
                        .help("Streams this vibration to a DualSense's voice coils at 3 kHz over Bluetooth, as the game does")
                        #endif
                        Button("Approximate, through Core Haptics") {
                            guard let take else { return }
                            do { try feel.play(take, hits: hits) } catch { session.alert = error.localizedDescription }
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
                            .help("An editable Core Haptics pattern: the level and pitch as curves, a transient at each hit, with your hit edits")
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
                let hits = self.hits
                let marks = hits.map { $0.time / max(take.seconds, 1e-9) }
                let playhead = take.fraction(at: session.playhead)
                let seek: (Double) -> Void = { fraction in session.seek(to: fraction * take.seconds) }
                HapticLane(title: "Sound", symbol: "waveform", samples: take.sound, tint: .secondary, hits: [],
                           playhead: playhead, playing: session.isPlaying, seek: seek)
                HitRuler(hits: hits, seconds: take.seconds, selected: selectedHit, playhead: playhead, playing: session.isPlaying,
                         select: { hit in
                             selectedHit = hit?.time
                             hitDraft = nil
                             if let hit { session.seek(to: hit.time) }
                         },
                         add: { addHit(at: $0) }, seek: seek,
                         step: { forward in
                             if let next = HapticHit.step(from: selectedHit, in: hits, forward: forward) {
                                 selectedHit = next.time
                                 hitDraft = nil
                                 session.seek(to: next.time)
                             }
                         },
                         delete: deleteSelectedHit)
                hitRow(hits)
                if !padSpeaker.isEmpty {
                    HapticLane(title: "Pad speaker", symbol: "speaker.wave.1", samples: padSpeaker, tint: .indigo, hits: [],
                               playhead: playhead, playing: session.isPlaying, seek: seek)
                        .help("What the controller's small speaker would play of this sound: no deep bass, its harmonics instead")
                }
                HapticLane(title: "Left hand", symbol: "l.joystick", samples: take.left, tint: .teal, hits: marks,
                           playhead: playhead, playing: session.isPlaying, seek: seek)
                HapticLane(title: "Right hand", symbol: "r.joystick", samples: take.right, tint: .orange, hits: marks,
                           playhead: playhead, playing: session.isPlaying, seek: seek)
                HandLevels(take: take, playhead: session.playhead, playing: session.isPlaying)
                HStack(spacing: 22) {
                    stat("Hits found", "\(take.onsets)")
                        .help("Onsets the converter turned into bursts; the marks on the hand lanes show where")
                    stat("Hits in pattern", "\(hits.count)")
                        .help("The taps the AHAP export and Feel on Controller play, after your edits")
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
                } actions: {
                    Button("Feel This Project", systemImage: "waveform.badge.magnifyingglass") { render() }
                        .buttonStyle(.glassProminent)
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
                Button("Reset") {
                    // The sliders only: Revert Hits undoes hit edits, and the game host's settings below keep their own resets.
                    project.haptics = HapticFeelSettings().keepingHostSettings(of: settings)
                }
                .disabled(settings.conversion == HapticFeelSettings())
            }
            Grid(alignment: .leading, horizontalSpacing: 14, verticalSpacing: 10) {
                slider("Strength", "Overall level into the grips", s.strength, 0...2)
                slider("Low end", "Rumble and thump, felt as they are", s.lowEnd, 0...2)
                slider("Buzz", "Brighter sound, felt as a tone that follows its pitch and decay", s.buzz, 0...2)
                slider("Hits", "A short burst at each onset", s.hits, 0...2)
                slider("Left and right", "How far a sound to one side leans into that hand", s.spread, 0...3)
            }
            #if MARATHON_SPATIAL_LINKED
            Divider()
            BassHandoffRows(handoff: s.bassHandoff, render: project.render)
            #endif
        }
        .padding(Theme.Space.two)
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
        let duration = seconds, settings = settings, listening = project.render
        task = Task {
            do {
                let configuration = try await ProjectCompiler.configuration(project: snapshot, store: .shared, sampleRate: Self.sampleRate)
                let request = RenderRequest(startSeconds: 0, durationSeconds: duration, blockFrames: 1024,
                                            frame: { ProjectCompiler.frame(project: snapshot, time: $0) },
                                            strikes: snapshot.strikes.filter { $0.timeSeconds < duration }.sorted { $0.timeSeconds < $1.timeSeconds })
                let result = try await Task.detached(priority: .userInitiated) {
                    let stereo = try HapticRender.renderStereo(configuration, request)
                    let take = try HapticRender.convert(stereo: stereo, sampleRate: Self.sampleRate, settings: settings, render: listening)
                    return (stereo, take, try HapticRender.controllerSpeaker(take.sound, sampleRate: Self.sampleRate),
                            HapticPattern.analyse(take))
                }.value
                try Task.checkCancellation()
                (stereo, take, padSpeaker, analysis) = result
                session.sounds.play(.renderComplete)
            } catch is CancellationError {
            } catch {
                failure = error.localizedDescription
                take = nil
                analysis = nil
                session.sounds.play(.error)
            }
            rendering = false
        }
        #endif
    }

    private func reconvert() {
        #if MARATHON_SPATIAL_LINKED
        guard !stereo.isEmpty, !rendering else { return }
        let stereo = stereo, settings = settings, listening = project.render
        task?.cancel()
        task = Task {
            let converted = await Task.detached(priority: .userInitiated) { () -> (HapticTake, HapticPattern.Analysis)? in
                guard let take = try? HapticRender.convert(stereo: stereo, sampleRate: Self.sampleRate, settings: settings, render: listening)
                else { return nil }
                return (take, HapticPattern.analyse(take))
            }.value
            if !Task.isCancelled, let converted { (take, analysis) = converted }
        }
        #endif
    }

    private func exportPattern() {
        guard let take else { return }
        let panel = NSSavePanel()
        panel.allowedContentTypes = [UTType(filenameExtension: "ahap") ?? .json]
        panel.nameFieldStringValue = "Marathon Spatial haptics.ahap"
        guard panel.runModal() == .OK, let url = panel.url else { return }
        do { try HapticPattern.ahapData(take, transients: hits).write(to: url, options: .atomic) } catch { session.alert = error.localizedDescription }
    }

    // MARK: Hits

    /// The hits the analysis found, then the project's edits: what the ruler shows, export writes and the controller plays.
    private var hits: [HapticHit] { settings.hitEdits.apply(to: analysis?.transients ?? []) }

    private func isFound(_ time: Double) -> Bool {
        (analysis?.transients ?? []).contains { abs($0.time - time) <= HapticHitEdits.tolerance }
    }

    /// One edit to the hits, written to the project (so the document's undo records it) under `name` in the Edit menu.
    private func editHits(_ name: String, _ change: (inout HapticHitEdits) -> Void) {
        var s = settings
        change(&s.hitEdits)
        guard s != settings else { return }
        project.haptics = s
        undoManager?.setActionName(name)
    }

    /// A new hit where the ruler was Option-clicked, as strong and as sharp as the take is there.
    private func addHit(at time: Double) {
        guard let take else { return }
        let time = (min(take.seconds, max(0, time)) * 1000).rounded() / 1000
        var intensity = 0.7, sharpness = 0.5
        if let a = analysis, a.frameSeconds > 0, !a.intensity.isEmpty {
            let f = min(a.intensity.count - 1, Int(time / a.frameSeconds))
            intensity = max(0.5, a.intensity[f])
            sharpness = a.sharpness[f]
        }
        editHits("Add Hit") { $0.add(HapticHit(time: time, intensity: intensity, sharpness: sharpness), found: analysis?.transients ?? []) }
        selectedHit = time
        hitDraft = nil
    }

    /// Takes out the selected hit and selects the next, so a run of hits can be culled with Delete alone.
    private func deleteSelectedHit() {
        guard let time = selectedHit, hits.contains(where: { abs($0.time - time) <= HapticHitEdits.tolerance }) else { return }
        editHits("Delete Hit") { $0.remove(at: time) }
        let rest = hits
        selectedHit = (rest.first { $0.time > time } ?? rest.last)?.time
        hitDraft = nil
    }

    private func commitHit(_ hit: HapticHit) {
        editHits("Change Hit") { $0.update(hit, found: isFound(hit.time)) }
        hitDraft = nil
    }

    /// The selected hit's values with sliders, or how to edit hits when none is selected.
    @ViewBuilder private func hitRow(_ hits: [HapticHit]) -> some View {
        let current = selectedHit.flatMap { t in hits.first { abs($0.time - t) <= HapticHitEdits.tolerance } }
        HStack(spacing: 12) {
            Color.clear.frame(width: 118, height: 1)
            if let current {
                let hit = hitDraft.flatMap { abs($0.time - current.time) <= HapticHitEdits.tolerance ? $0 : nil } ?? current
                HStack(spacing: 14) {
                    Circle().fill(HitRuler.colour(hit.sharpness)).frame(width: 9, height: 9)
                    Text("Hit at \(hit.time.formatted(.number.precision(.fractionLength(3)))) s")
                        .font(.callout.monospacedDigit())
                    hitSlider("Intensity", hit.intensity, help: "How hard the tap is") { var h = hit; h.intensity = $0; return h }
                    hitSlider("Sharpness", hit.sharpness, help: "The tap's pitch: soft and round to crisp and bright") { var h = hit; h.sharpness = $0; return h }
                    Spacer(minLength: 0)
                    Button("Delete", systemImage: "trash", role: .destructive) { deleteSelectedHit() }
                        .labelStyle(.iconOnly)
                        .buttonStyle(.glass)
                        .help("Take this hit out (Delete)")
                }
                .padding(.horizontal, 12)
                .padding(.vertical, 6)
                .glassEffect(.regular, in: .capsule)
                .transition(.opacity.combined(with: .move(edge: .top)))
            } else {
                Text("Click a hit to edit it. Option-click the ruler to add one; ← and → step between hits.")
                    .font(.callout)
                    .foregroundStyle(.secondary)
                Spacer(minLength: 0)
                if !settings.hitEdits.isEmpty {
                    Button("Revert Hits", systemImage: "arrow.uturn.backward") {
                        editHits("Revert Hits") { $0 = HapticHitEdits() }
                    }
                    .buttonStyle(.glass)
                    .help("Back to the hits the converter found")
                }
            }
        }
        .animation(.snappy(duration: 0.2), value: current?.time)
    }

    private func hitSlider(_ title: String, _ value: Double, help: String, with: @escaping (Double) -> HapticHit) -> some View {
        HStack(spacing: 6) {
            Text(title).font(.callout).foregroundStyle(.secondary)
            Slider(value: Binding(get: { value }, set: { v in
                // A drag keeps a draft and commits once at the end; a keyboard or VoiceOver step commits at once.
                if hitSliding { hitDraft = with(v) } else { commitHit(with(v)) }
            }), in: 0...1) { editing in
                hitSliding = editing
                if !editing, let draft = hitDraft { commitHit(draft) }
            }
            .frame(width: 130)
            Text("\(Int((value * 100).rounded())) %").font(.callout.monospacedDigit()).frame(width: 40, alignment: .trailing)
        }
        .help(help)
        .accessibilityElement(children: .combine)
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
    /// The transport's position as a fraction of the lane, nil past its end.
    var playhead: Double?
    var playing: Bool
    /// Called with the fraction of the lane that was clicked or dragged to.
    var seek: (Double) -> Void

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
            .overlay(alignment: .leading) {
                GeometryReader { geo in
                    if let playhead {
                        Capsule()
                            .fill(playing ? Color.accentColor : Color.primary.opacity(0.5))
                            .frame(width: 2, height: geo.size.height + 10)
                            .offset(x: CGFloat(playhead) * geo.size.width - 1, y: -5)
                    }
                }
                .allowsHitTesting(false)
            }
            .overlay {
                // Click or drag along the lane to move the transport there.
                GeometryReader { geo in
                    Color.clear
                        .contentShape(.rect)
                        .gesture(DragGesture(minimumDistance: 0).onChanged { value in
                            guard geo.size.width > 0 else { return }
                            seek(min(1, max(0, value.location.x / geo.size.width)))
                        })
                }
            }
            .accessibilityHidden(true)
        }
        .accessibilityElement(children: .combine)
    }
}

/// Each hand's level at the playhead, read from the take: what the grips are doing right now, without a controller attached.
private struct HandLevels: View {
    var take: HapticTake
    var playhead: Double
    var playing: Bool

    var body: some View {
        let levels = take.fraction(at: playhead) == nil ? (left: Float(0), right: Float(0)) : take.levels(at: playhead)
        HStack(spacing: 12) {
            Label("Now", systemImage: playing ? "dot.radiowaves.left.and.right" : "pause.circle")
                .frame(width: 118, alignment: .leading)
                .foregroundStyle(playing ? .primary : .secondary)
            VStack(spacing: 5) {
                bar("L", levels.left, .teal)
                bar("R", levels.right, .orange)
            }
        }
        .opacity(playing ? 1 : 0.6)
        .accessibilityElement(children: .ignore)
        .accessibilityLabel("Hand levels at the playhead")
        .accessibilityValue("Left \(percent(levels.left)), right \(percent(levels.right))")
    }

    private func bar(_ name: String, _ level: Float, _ tint: Color) -> some View {
        HStack(spacing: 6) {
            Text(name).font(.caption2.monospaced()).foregroundStyle(.secondary)
            GeometryReader { geo in
                ZStack(alignment: .leading) {
                    Capsule().fill(.quaternary)
                    Capsule().fill(tint.gradient).frame(width: geo.size.width * CGFloat(min(1, max(0, level))))
                }
            }
            .frame(height: 8)
            Text(percent(level)).font(.caption2.monospacedDigit()).frame(width: 36, alignment: .trailing)
        }
        .animation(.linear(duration: 0.05), value: level)
    }

    private func percent(_ level: Float) -> String { "\(Int((min(1, max(0, level)) * 100).rounded())) %" }
}

/// The hits along the take: a tick per hit, as tall as the hit is strong and coloured by its sharpness, under a seconds grid
/// that keeps its labels apart at any width. Click a tick to select it, Option-click to add a hit, click elsewhere to seek.
private struct HitRuler: View {
    var hits: [HapticHit]
    var seconds: Double
    var selected: Double?
    /// The transport's position as a fraction of the take, nil past its end.
    var playhead: Double?
    var playing: Bool
    var select: (HapticHit?) -> Void
    var add: (Double) -> Void
    var seek: (Double) -> Void
    var step: (_ forward: Bool) -> Void
    var delete: () -> Void
    @FocusState private var focused: Bool

    private static let labelBand: CGFloat = 14
    /// How near a click must land to a tick to pick it, in points.
    private static let reach: CGFloat = 6

    /// Soft taps are a deep blue, sharp ones a bright amber.
    static func colour(_ sharpness: Double) -> Color {
        let s = min(1, max(0, sharpness))
        return Color(hue: 0.62 - 0.53 * s, saturation: 0.72, brightness: 0.78 + 0.2 * s)
    }

    private func isSelected(_ hit: HapticHit) -> Bool {
        selected.map { abs($0 - hit.time) <= HapticHitEdits.tolerance } ?? false
    }

    var body: some View {
        HStack(spacing: 12) {
            Label("Hits", systemImage: "bolt")
                .frame(width: 118, alignment: .leading)
            GeometryReader { geo in
                let size = geo.size
                ruler(size)
                    .overlay(alignment: .leading) { playheadMark(size) }
                    .contentShape(.rect)
                    .onTapGesture(coordinateSpace: .local) { point in tap(point, width: size.width) }
                    .accessibilityElement(children: .contain)
                    .accessibilityLabel("Hits")
                    .accessibilityHint("Left and right arrows step between hits; Delete removes the selected hit")
                    .accessibilityChildren { tickElements(size) }
            }
            .frame(height: 46)
            .background(.quaternary.opacity(0.35), in: .rect(cornerRadius: 8))
            .overlay {
                RoundedRectangle(cornerRadius: 8)
                    .strokeBorder(Color.accentColor.opacity(focused ? 0.7 : 0), lineWidth: 1.5)
                    .allowsHitTesting(false)
            }
            .focusable()
            .focused($focused)
            .focusEffectDisabled()
            .onKeyPress(.leftArrow) { step(false); return .handled }
            .onKeyPress(.rightArrow) { step(true); return .handled }
            .onKeyPress(.escape) {
                guard selected != nil else { return .ignored }
                select(nil)
                return .handled
            }
            .onDeleteCommand { delete() }
        }
    }

    private func x(_ time: Double, _ width: CGFloat) -> CGFloat {
        seconds > 0 ? CGFloat(time / seconds) * width : 0
    }

    private func ruler(_ size: CGSize) -> some View {
        Canvas { context, size in
            let band = Self.labelBand
            let step = HapticRuler.step(seconds: seconds, width: size.width)
            // The grid: a line and a label each step, a fainter line half way.
            for mark in HapticRuler.marks(seconds: seconds, step: step / 2) {
                let px = x(mark, size.width)
                let major = abs((mark / step).rounded() - mark / step) < 1e-6
                context.fill(Path(CGRect(x: px - 0.25, y: major ? band - 2 : band + 4, width: 0.5, height: size.height)),
                             with: .color(.secondary.opacity(major ? 0.32 : 0.16)))
                if major, px < size.width - 18 {
                    context.draw(Text(HapticRuler.label(mark, step: step)).font(.caption2.monospacedDigit()).foregroundStyle(.secondary),
                                 at: CGPoint(x: px + 3, y: 1), anchor: .topLeading)
                }
            }
            // The ticks, from the floor up.
            let room = size.height - band - 4
            for hit in hits {
                let px = x(hit.time, size.width)
                let h = 4 + CGFloat(min(1, max(0, hit.intensity))) * (room - 4)
                let tick = CGRect(x: px - 1.5, y: size.height - 2 - h, width: 3, height: h)
                if isSelected(hit) {
                    context.fill(Path(roundedRect: tick.insetBy(dx: -3.5, dy: -3), cornerRadius: 5), with: .color(.accentColor.opacity(0.28)))
                    context.fill(Path(ellipseIn: CGRect(x: px - 3, y: tick.minY - 9, width: 6, height: 6)), with: .color(.accentColor))
                }
                context.fill(Path(roundedRect: tick, cornerRadius: 1.5), with: .color(Self.colour(hit.sharpness)))
            }
        }
    }

    @ViewBuilder private func playheadMark(_ size: CGSize) -> some View {
        if let playhead {
            Capsule()
                .fill(playing ? Color.accentColor : Color.primary.opacity(0.5))
                .frame(width: 2, height: size.height)
                .offset(x: CGFloat(playhead) * size.width - 1)
                .allowsHitTesting(false)
        }
    }

    /// One accessibility element per tick, where the tick is, so VoiceOver can read and pick each hit.
    private func tickElements(_ size: CGSize) -> some View {
        ZStack(alignment: .topLeading) {
            ForEach(hits, id: \.time) { hit in
                Color.clear
                    .frame(width: 10, height: size.height)
                    .offset(x: x(hit.time, size.width) - 5)
                    .accessibilityElement()
                    .accessibilityLabel("Hit at \(hit.time.formatted(.number.precision(.fractionLength(2)))) seconds")
                    .accessibilityValue("Intensity \(Int((hit.intensity * 100).rounded())) %, sharpness \(Int((hit.sharpness * 100).rounded())) %")
                    .accessibilityAddTraits(isSelected(hit) ? [.isButton, .isSelected] : .isButton)
                    .accessibilityAction { select(hit) }
                    .accessibilityAction(named: "Delete") {
                        select(hit)
                        delete()
                    }
            }
        }
        .frame(width: size.width, height: size.height, alignment: .topLeading)
    }

    private func tap(_ point: CGPoint, width: CGFloat) {
        focused = true
        guard width > 0, seconds > 0 else { return }
        let fraction = min(1, max(0, point.x / width))
        if NSEvent.modifierFlags.contains(.option) {
            add(fraction * seconds)
            return
        }
        let time = fraction * seconds
        if let hit = HapticHit.nearest(to: time, in: hits, within: Double(Self.reach / width) * seconds) {
            select(hit)
        } else {
            select(nil)
            seek(fraction)
        }
    }
}

#if MARATHON_SPATIAL_LINKED
/// The bass handoff for the project's output: what the grips carry below the split and above it, and why.
struct BassHandoffRows: View {
    @Binding var handoff: BassHandoff?
    var render: RenderSettings
    @State private var showGains = false

    var body: some View {
        VStack(alignment: .leading, spacing: Theme.Space.one) {
            Toggle(isOn: Binding(get: { handoff != nil }, set: { handoff = $0 ? (handoff ?? BassHandoff()) : nil })) {
                VStack(alignment: .leading, spacing: Theme.Space.hairline) {
                    Text("Hand off bass to the room")
                    Text("The grips carry only the felt bass your speakers cannot play; on headphones, all of it.")
                        .font(.callout).foregroundStyle(.secondary)
                }
            }
            .toggleStyle(.switch)
            if let h = handoff {
                let split = try? HapticRender.bassSplit(h, render: render)
                if let split { BassSplitReadout(split: split, output: render.hapticOutputKind) }
                if render.hapticOutputKind == .stereoSpeakers, split?.cutoffSource == .assumed {
                    Picker("Speakers", selection: Binding(get: { h.builtInSpeakers }, set: { handoff?.builtInSpeakers = $0 })) {
                        Text("Computer's own").tag(true)
                        Text("Desk speakers").tag(false)
                    }
                    .pickerStyle(.segmented)
                    .fixedSize()
                    .help("Nothing measured, so the speakers' reach is assumed: about 160 Hz for a laptop, 90 Hz for desk speakers")
                }
                DisclosureGroup("Band gains", isExpanded: $showGains) {
                    Grid(alignment: .leading, horizontalSpacing: Theme.Space.oneHalf, verticalSpacing: Theme.Space.one) {
                        gain("Low on headphones", \.headphoneLowGain, 0...2, BassHandoff().headphoneLowGain)
                        gain("Low floor with a subwoofer", \.subLowGain, 0...1, BassHandoff().subLowGain)
                        gain("Above the split", \.highGain, 0...2, BassHandoff().highGain)
                    }
                }
            }
        }
    }

    private func gain(_ title: String, _ key: WritableKeyPath<BassHandoff, Double>, _ range: ClosedRange<Double>, _ standard: Double) -> some View {
        GridRow {
            Text(title).gridColumnAlignment(.trailing)
            Slider(value: Binding(get: { handoff?[keyPath: key] ?? standard }, set: { handoff?[keyPath: key] = $0 }), in: range)
                .frame(minWidth: 180)
                .accessibilityLabel(title)
            Text((handoff?[keyPath: key] ?? standard).formatted(.number.precision(.fractionLength(2))))
                .monospacedDigit().foregroundStyle(.secondary).frame(width: Theme.Readout.short, alignment: .trailing)
            Button("Reset", systemImage: "arrow.uturn.backward") { handoff?[keyPath: key] = standard }
                .labelStyle(.iconOnly).buttonStyle(.borderless)
                .disabled((handoff?[keyPath: key] ?? standard) == standard)
                .help("Back to \(standard.formatted())")
        }
    }
}

/// The split and the two gains, with where the room's reach came from.
private struct BassSplitReadout: View {
    var split: HapticBandSplit
    var output: HapticOutputKind

    var body: some View {
        HStack(spacing: Theme.Space.three) {
            fact("Output", output.title)
            fact("Split", split.splitHz.formatted(.number.precision(.fractionLength(0))) + " Hz")
            fact("Low band", "×" + split.lowGain.formatted(.number.precision(.fractionLength(2))))
            fact("High band", "×" + split.highGain.formatted(.number.precision(.fractionLength(2))))
            fact("Room reaches", reach)
        }
        .accessibilityElement(children: .combine)
    }

    private var reach: String {
        switch split.cutoffSource {
        case .none: "Nothing (headphones)"
        case .assumed: "\(Int(split.speakerCutoffHz.rounded())) Hz, assumed"
        case .virtualBass: "\(Int(split.speakerCutoffHz.rounded())) Hz, virtual bass"
        case .measured: "\(Int(split.speakerCutoffHz.rounded())) Hz, measured"
        case .subwoofer: "\(Int(split.speakerCutoffHz.rounded())) Hz, subwoofer"
        }
    }

    private func fact(_ title: String, _ value: String) -> some View {
        VStack(alignment: .leading, spacing: Theme.Space.hairline) {
            Text(title).font(.caption).foregroundStyle(.secondary)
            Text(value).font(.callout.monospacedDigit())
        }
    }
}
#endif
