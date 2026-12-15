import StudioKit
import SwiftUI
#if MARATHON_SPATIAL_LINKED
import StudioRender
#endif

/// What happens to the finished mix on its way out: dynamics with a live loudness meter, quiet-listening compensation and,
/// on headphones, the stereo virtualizer. Each control writes the document's output settings only when it is changed.
struct OutputInspector: View {
    @Binding var project: SpatialProject
    var session: ProjectSession

    private var processing: Binding<OutputProcessing> { $project.render.processing }

    private func option(_ key: WritableKeyPath<RenderSettings, Bool?>) -> Binding<Bool> {
        Binding(get: { project.render[keyPath: key] == true }, set: { project.render[keyPath: key] = $0 ? true : nil })
    }

    var body: some View {
        Section("Output") {
            if let route = session.meters.routeSummary {
                Text(route).font(.caption).monospacedDigit().fixedSize(horizontal: false, vertical: true)
                    .help("Reported device and converter delay. Additional wireless and speaker processing may increase latency.")
            }
            DisclosureGroup("Experimental acoustics") {
                Toggle("Full-band air absorption", isOn: option(\.fullBandAir))
                Toggle("Octave reflections on shared voices", isOn: option(\.octaveReflections))
                if project.render.output == .binaural {
                    Toggle("Third-octave room tail", isOn: option(\.fineRoomTail))
                    Toggle("HRTF convolution tail", isOn: option(\.convolutionHRTF))
                }
                Text("These options increase render cost. The convolution decoder adds 64 samples of delay. Listening and M3 validation are pending.")
                    .font(.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
            }
            DynamicsChooser(selection: processing.dynamics)
            LoudnessMeterCard(reading: session.meters.loudness, target: project.render.processing.loudnessTargetLUFS,
                              dynamics: project.render.processing.dynamics)
            LabeledContent("Loudness target") {
                Picker("Loudness target", selection: processing.loudnessTargetLUFS) {
                    Text("Off").tag(Double?.none)
                    Divider()
                    Text("-14 LUFS (streaming)").tag(Double?.some(-14))
                    Text("-16 LUFS (headphones, mobile)").tag(Double?.some(-16))
                    Text("-18 LUFS (console)").tag(Double?.some(-18))
                    Text("-23 LUFS (broadcast)").tag(Double?.some(-23))
                }
                .labelsHidden()
                .fixedSize()
            }
            .help("Moves the output toward this loudness over a few seconds, within 12 dB either way")

            Toggle("Quiet listening", isOn: processing.quietListening)
                .help("As the master volume goes down, puts back the bass and treble the ear stops hearing at low levels")
            QuietListeningCurve(volumeDB: project.render.masterGainDB, enabled: project.render.processing.quietListening)
                .frame(height: 64)
            Text(quietCaption).font(.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)

            if project.render.output == .binaural {
                Toggle("Stereo virtualizer", isOn: processing.virtualizer)
                    .help("Plays stereo beds as two speakers in front of you instead of inside your head")
                if project.render.processing.virtualizer {
                    LabeledContent("Speaker angle") {
                        HStack {
                            Slider(value: processing.virtualizerAngleDegrees, in: 10...45, step: 1)
                            Text("±\(Int(project.render.processing.virtualizerAngleDegrees))°").monospacedDigit().frame(width: 44, alignment: .trailing)
                        }
                    }
                    LabeledContent("Room") {
                        HStack {
                            Slider(value: processing.virtualizerRoom, in: 0...1, step: 0.05)
                            Text("\(Int((project.render.processing.virtualizerRoom * 100).rounded())) %").monospacedDigit().frame(width: 44, alignment: .trailing)
                        }
                    }
                }
                Text(virtualizerCaption).font(.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
            }
            if project.render.output == .stereo || project.render.output == .speakers3D {
                Picker("Speaker setup", selection: Binding(
                    get: { project.render.speakerProfile },
                    set: { if let choice = $0 { project.render.selectSpeakerProfile(choice) } else { project.render.speakerProfile = nil } }
                )) {
                    Text("Manual").tag(SpeakerProfile?.none)
                    ForEach(SpeakerProfile.allCases, id: \.self) { Text($0.title).tag(Optional($0)) }
                }
                if let profile = project.render.speakerProfile {
                    Text(profile.assumption).font(.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
                }
                SpeakerCalibrationRows(render: $project.render, session: session)
            }
        }
    }

    private var quietCaption: String {
        let volume = project.render.masterGainDB
        guard project.render.processing.quietListening else {
            return "Follows the master volume. At 0 dB the mix plays as it was balanced; below it, the lost lows and highs come back."
        }
        if volume >= -0.5 { return "Master at 0 dB: the mix's own level, so nothing changes. Turn the master down to hear it work." }
        return String(format: "Master at %.0f dB: the curve shows what is restored.", volume)
    }

    private var virtualizerCaption: String {
        let stereoBeds = project.beds.filter { bed in project.clip(bed.clip).map { AmbisonicBed.isStereo(channels: $0.channels) } ?? false }
        if stereoBeds.isEmpty { return "Acts on plain stereo: add a stereo clip as a stereo bed (Audio list, right-click) to hear it." }
        return "Acts on \(stereoBeds.count == 1 ? "the stereo bed" : "\(stereoBeds.count) stereo beds"); the 3D scene is already binaural."
    }
}

/// The four dynamics presets as tiles, like the output chooser above them.
private struct DynamicsChooser: View {
    @Binding var selection: DynamicsPreset

    private func symbol(_ p: DynamicsPreset) -> String {
        switch p {
        case .off: "waveform"
        case .cinematic: "film"
        case .night: "moon.stars"
        case .smallSpeakers: "laptopcomputer"
        }
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            Text("Dynamics").font(.subheadline).foregroundStyle(.secondary)
            HStack(spacing: 8) {
                ForEach(DynamicsPreset.allCases) { preset in
                    Button { selection = preset } label: {
                        VStack(spacing: 5) {
                            Image(systemName: symbol(preset)).font(.title3).frame(height: 22)
                            Text(preset.title).font(.caption.weight(.medium)).lineLimit(1).minimumScaleFactor(0.75)
                        }
                        .frame(maxWidth: .infinity, minHeight: 54)
                        .contentShape(.rect(cornerRadius: 10))
                    }
                    .buttonStyle(.plain)
                    .foregroundStyle(selection == preset ? Color.accentColor : .primary)
                    .background(selection == preset ? Color.accentColor.opacity(0.14) : Color.secondary.opacity(0.08), in: .rect(cornerRadius: 10))
                    .overlay(RoundedRectangle(cornerRadius: 10).strokeBorder(selection == preset ? Color.accentColor : .clear, lineWidth: 1.5))
                    .accessibilityLabel(preset.title)
                    .accessibilityAddTraits(selection == preset ? .isSelected : [])
                    .help(preset.summary)
                }
            }
            Text(selection.summary).font(.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
        }
        .padding(.vertical, 2)
    }
}

/// BS.1770 loudness: momentary and short-term bars against the target, the integrated figure since Play, and the gain the
/// dynamics take. Numbers beside every bar, so nothing is read from colour alone.
private struct LoudnessMeterCard: View {
    var reading: LoudnessReading?
    var target: Double?
    var dynamics: DynamicsPreset

    private static let floor = -60.0

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack(alignment: .firstTextBaseline) {
                VStack(alignment: .leading, spacing: 0) {
                    Text(format(reading?.integratedLUFS))
                        .font(.system(.title2, design: .rounded).weight(.semibold).monospacedDigit())
                        .contentTransition(.numericText())
                    Text("LUFS integrated, since Play").font(.caption2).foregroundStyle(.secondary)
                }
                Spacer()
                VStack(alignment: .trailing, spacing: 2) {
                    readout("Gain reduction", reading.map { $0.gainReductionDB }, active: dynamics != .off)
                    readout("Normalisation", reading.map { $0.normalisationDB }, active: target != nil)
                }
            }
            bar("M", reading?.momentaryLUFS, help: "Momentary, 400 ms")
            bar("S", reading?.shortTermLUFS, help: "Short-term, 3 s")
        }
        .padding(10)
        .background(Color.secondary.opacity(0.08), in: .rect(cornerRadius: 10))
        .accessibilityElement(children: .ignore)
        .accessibilityLabel("Loudness")
        .accessibilityValue("Integrated \(format(reading?.integratedLUFS)) LUFS, short-term \(format(reading?.shortTermLUFS)) LUFS")
    }

    private func format(_ lufs: Double?) -> String {
        guard let lufs, lufs.isFinite, lufs > -99 else { return "–" }
        return String(format: "%.1f", lufs)
    }

    private func readout(_ name: String, _ db: Double?, active: Bool) -> some View {
        HStack(spacing: 6) {
            Text(name).font(.caption2).foregroundStyle(.secondary)
            Text(active ? db.map { String(format: "%+.1f dB", abs($0) < 0.05 ? 0 : $0) } ?? "–" : "Off")
                .font(.caption.monospacedDigit())
                .foregroundStyle(active ? .primary : .tertiary)
                .frame(width: 58, alignment: .trailing)
        }
    }

    private func position(_ lufs: Double) -> CGFloat { CGFloat(max(0, min(1, (lufs - Self.floor) / -Self.floor))) }

    private func bar(_ name: String, _ lufs: Double?, help: String) -> some View {
        HStack(spacing: 6) {
            Text(name).font(.caption2.monospaced()).foregroundStyle(.secondary).frame(width: 10)
            GeometryReader { geo in
                ZStack(alignment: .leading) {
                    Capsule().fill(.quaternary)
                    Capsule()
                        .fill(LinearGradient(colors: [.teal.opacity(0.75), .green.opacity(0.85), .yellow, .orange], startPoint: .leading, endPoint: .trailing))
                        .frame(width: geo.size.width)
                        .mask(alignment: .leading) {
                            Capsule().frame(width: geo.size.width * position(lufs.flatMap { $0.isFinite ? $0 : nil } ?? Self.floor))
                        }
                    if let target {
                        Rectangle().fill(Color.primary.opacity(0.7)).frame(width: 1.5, height: 10)
                            .offset(x: geo.size.width * position(target) - 0.75)
                    }
                }
                .animation(.smooth(duration: 0.12), value: lufs ?? Self.floor)
            }
            .frame(height: 7)
            Text(format(lufs)).font(.caption2.monospacedDigit()).frame(width: 34, alignment: .trailing)
        }
        .help(help)
    }
}

/// The quiet-listening response at the current master volume: dB against frequency, 20 Hz to 20 kHz.
private struct QuietListeningCurve: View {
    var volumeDB: Double
    var enabled: Bool

    private static let frequencies = logFrequencies(count: 72)
    private static let range = 15.0

    private static func logFrequencies(count: Int) -> [Double] {
        (0..<count).map { 20 * pow(1000, Double($0) / Double(count - 1)) }
    }

    private var curve: [Double] {
        #if MARATHON_SPATIAL_LINKED
        OutputDSP.quietListeningCurve(volumeDB: volumeDB, frequencies: Self.frequencies)
        #else
        Self.frequencies.map { _ in 0 }
        #endif
    }

    var body: some View {
        let values = curve
        Canvas { c, size in
            let x = { (i: Int) in size.width * CGFloat(i) / CGFloat(values.count - 1) }
            let y = { (db: Double) in size.height / 2 - size.height / 2 * CGFloat(max(-Self.range, min(Self.range, db)) / Self.range) }
            // Decade lines at 100 Hz, 1 kHz and 10 kHz, and the 0 dB line.
            for decade in [100.0, 1000, 10000] {
                let fx = size.width * CGFloat(log10(decade / 20) / 3)
                var line = Path(); line.move(to: CGPoint(x: fx, y: 0)); line.addLine(to: CGPoint(x: fx, y: size.height))
                c.stroke(line, with: .color(.secondary.opacity(0.18)), lineWidth: 0.5)
                c.draw(Text(decade >= 1000 ? "\(Int(decade / 1000))k" : "\(Int(decade))").font(.system(size: 8)).foregroundStyle(.secondary),
                       at: CGPoint(x: fx + 2, y: size.height - 5), anchor: .leading)
            }
            var zero = Path(); zero.move(to: CGPoint(x: 0, y: size.height / 2)); zero.addLine(to: CGPoint(x: size.width, y: size.height / 2))
            c.stroke(zero, with: .color(.secondary.opacity(0.35)), style: StrokeStyle(lineWidth: 0.5, dash: [3, 3]))
            guard values.count > 1 else { return }
            var line = Path()
            for (i, db) in values.enumerated() {
                let p = CGPoint(x: x(i), y: y(db))
                if i == 0 { line.move(to: p) } else { line.addLine(to: p) }
            }
            var fill = line
            fill.addLine(to: CGPoint(x: size.width, y: size.height / 2))
            fill.addLine(to: CGPoint(x: 0, y: size.height / 2))
            fill.closeSubpath()
            let tint = enabled ? Color.accentColor : Color.secondary
            c.fill(fill, with: .color(tint.opacity(0.15)))
            c.stroke(line, with: .color(tint.opacity(enabled ? 1 : 0.6)), style: StrokeStyle(lineWidth: 1.5, lineCap: .round, lineJoin: .round))
            if let peak = values.max(), peak >= 0.5 {
                c.draw(Text(String(format: "+%.0f dB", peak)).font(.system(size: 9).monospacedDigit()).foregroundStyle(tint),
                       at: CGPoint(x: 4, y: 4), anchor: .topLeading)
            }
        }
        .padding(.vertical, 2)
        .background(Color.secondary.opacity(0.06), in: .rect(cornerRadius: 8))
        .animation(.smooth, value: volumeDB)
        .accessibilityElement()
        .accessibilityLabel("Quiet listening response")
        .accessibilityValue(String(format: "Up to %.0f dB of boost at a master volume of %.0f dB", values.max() ?? 0, volumeDB))
    }
}
