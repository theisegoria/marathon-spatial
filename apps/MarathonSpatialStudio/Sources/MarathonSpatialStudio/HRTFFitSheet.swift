import AVFoundation
import StudioKit
import SwiftUI
#if MARATHON_SPATIAL_LINKED
import StudioRender
#endif

/// "Find My HRTF": a two-minute listening test. Each bundled head plays bursts from ahead or behind; the listener says which, and
/// the head they get right most often becomes the project's HRTF set. Everything heard is rendered by the library.
struct HRTFFitSheet: View {
    @Binding var project: SpatialProject
    var sets: [HRTFSetInfo]
    @Environment(\.dismiss) private var dismiss
    @State private var fit: HRTFFit
    @State private var player = AuditionPlayer()
    @State private var failure: String?
    @State private var played = false

    init(project: Binding<SpatialProject>, sets: [HRTFSetInfo]) {
        _project = project
        self.sets = sets
        _fit = State(initialValue: HRTFFit(candidates: sets.map(\.id), seed: UInt64.random(in: 1...UInt64.max)))
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 18) {
            HStack(alignment: .firstTextBaseline) {
                VStack(alignment: .leading, spacing: 4) {
                    Text("Find My HRTF").font(.title.bold())
                    Text("Put on headphones and turn their own spatial mode off. Play each sound and say where it came from.")
                        .foregroundStyle(.secondary)
                }
                Spacer()
                Button("Close") { dismiss() }.keyboardShortcut(.cancelAction)
            }
            ProgressView(value: Double(fit.answeredCount), total: Double(max(1, fit.trials.count))) {
                Text(fit.isFinished ? "Done" : "Sound \(fit.answeredCount + 1) of \(fit.trials.count)")
            }
            if fit.isFinished { results } else { trial }
            if let failure { Text(failure).font(.callout).foregroundStyle(.red) }
        }
        .padding(24)
        .frame(width: 520)
        .onDisappear { player.stop() }
    }

    private var trial: some View {
        VStack(spacing: 16) {
            Button(played ? "Play Again" : "Play", systemImage: "play.fill") { play() }
                .buttonStyle(.glassProminent)
                .controlSize(.large)
                .keyboardShortcut(.space, modifiers: [])
            HStack(spacing: 14) {
                answer("In front", "arrow.up", .front, "f")
                answer("Behind", "arrow.down", .behind, "b")
            }
            Button("Back One") { fit.undo(); played = false }
                .disabled(fit.answeredCount == 0)
                .buttonStyle(.borderless)
        }
        .frame(maxWidth: .infinity)
        .padding(.vertical, 8)
    }

    private func answer(_ title: String, _ symbol: String, _ side: HRTFFit.Side, _ key: Character) -> some View {
        Button {
            fit.answer(side)
            played = false
            if !fit.isFinished { play() }
        } label: {
            Label(title, systemImage: symbol).frame(minWidth: 140, minHeight: 32)
        }
        .buttonStyle(.glass)
        .controlSize(.large)
        .keyboardShortcut(KeyEquivalent(key), modifiers: [])
        .disabled(!played)
        .help(played ? "Press \(String(key).uppercased())" : "Play the sound first")
    }

    private var results: some View {
        VStack(alignment: .leading, spacing: 10) {
            ForEach(fit.scores) { score in
                HStack {
                    Text(name(score.set)).fontWeight(score.set == fit.best ? .semibold : .regular)
                    Spacer()
                    Gauge(value: score.fraction) {}
                        .gaugeStyle(.accessoryLinearCapacity)
                        .frame(width: 160)
                        .tint(score.set == fit.best ? .accentColor : .secondary)
                    Text("\(score.correct) of \(score.asked)").monospacedDigit().foregroundStyle(.secondary).frame(width: 56, alignment: .trailing)
                }
                .accessibilityElement(children: .combine)
            }
            if let best = fit.best {
                HStack {
                    Text(fit.scores.first.map { $0.fraction < 0.6 } == true
                         ? "No head stood out. Try again, or keep the one you know."
                         : "\(name(best)) suits you best.")
                        .foregroundStyle(.secondary)
                    Spacer()
                    Button("Use \(name(best))") {
                        project.render.hrtfSet = best
                        dismiss()
                    }
                    .buttonStyle(.glassProminent)
                    .keyboardShortcut(.defaultAction)
                }
            }
        }
    }

    private func name(_ id: String) -> String { sets.first { $0.id == id }?.name ?? id }

    private func play() {
        guard let trial = fit.current else { return }
        #if MARATHON_SPATIAL_LINKED
        let width = project.render.headWidthMetres
        do {
            let samples = try HRTFAudition.render(set: trial.set, azimuthDegrees: trial.azimuthDegrees, headWidth: width)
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
            engine.connect(node, to: engine.mainMixerNode, format: format)
            attached = true
        }
        if !engine.isRunning { try engine.start() }
        node.stop()
        node.scheduleBuffer(buffer, at: nil, options: [])
        node.play()
    }

    func stop() {
        node.stop()
        engine.stop()
    }
}
