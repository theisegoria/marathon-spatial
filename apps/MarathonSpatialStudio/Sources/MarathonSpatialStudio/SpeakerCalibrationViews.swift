import Charts
import StudioKit
import SwiftUI
#if MARATHON_SPATIAL_LINKED
import StudioRender
#endif

/// One speaker's calibration curves on a log frequency axis: as measured, the target, and the prediction with the correction.
struct CalibrationPlot: View {
    var calibration: SpeakerCalibration
    /// 0 left, 1 right.
    var speaker: Int
    var compact = false

    private struct Point: Identifiable {
        var id: String { "\(series)-\(hz)" }
        var series: String
        var hz: Double
        var db: Double
    }

    private var points: [Point] {
        guard calibration.gridHz.count > 1 else { return [] }
        var out: [Point] = []
        func add(_ name: String, _ curves: [[Double]]) {
            guard curves.indices.contains(speaker) else { return }
            for (hz, db) in zip(calibration.gridHz, curves[speaker]) where db.isFinite { out.append(Point(series: name, hz: hz, db: db)) }
        }
        add("Measured", calibration.measuredDB)
        add("Target", calibration.targetDB)
        add("Corrected", calibration.correctedDB)
        return out
    }

    /// The plot's level range: the curves' own, padded, at least 24 dB tall so a flat result does not look ragged.
    private var range: ClosedRange<Double> {
        let values = points.map(\.db)
        guard let lo = values.min(), let hi = values.max() else { return -12...12 }
        let mid = (lo + hi) / 2, half = max(12, (hi - lo) / 2 + 3)
        return (mid - half)...(mid + half)
    }

    var body: some View {
        Chart(points) { p in
            LineMark(x: .value("Frequency", p.hz), y: .value("Level", p.db), series: .value("Curve", p.series))
                .foregroundStyle(by: .value("Curve", p.series))
                .lineStyle(StrokeStyle(lineWidth: p.series == "Corrected" ? 2 : 1.2, dash: p.series == "Target" ? [4, 3] : []))
                .interpolationMethod(.monotone)
        }
        .chartForegroundStyleScale(["Measured": Theme.Plot.measured, "Target": Theme.Plot.target, "Corrected": Theme.Plot.result])
        .chartXScale(domain: 20...20000, type: .log)
        .chartYScale(domain: range)
        .chartXAxis {
            AxisMarks(values: [20, 50, 100, 200, 500, 1000, 2000, 5000, 10000, 20000]) { value in
                AxisGridLine()
                AxisValueLabel {
                    if let hz = value.as(Double.self) { Text(hz >= 1000 ? "\(Int(hz / 1000))k" : "\(Int(hz))") }
                }
            }
        }
        .chartYAxisLabel("dB")
        .chartLegend(compact ? .hidden : .visible)
        .accessibilityLabel("\(speaker == 0 ? "Left" : "Right") speaker response")
        .accessibilityValue(accessibilitySummary)
    }

    /// Spoken instead of the plot: how far the measured and corrected curves stray from the target, 100 Hz to 10 kHz.
    private var accessibilitySummary: String {
        func spread(_ curves: [[Double]]) -> Double? {
            guard curves.indices.contains(speaker), calibration.targetDB.indices.contains(speaker) else { return nil }
            let d = zip(zip(calibration.gridHz, curves[speaker]), calibration.targetDB[speaker])
                .filter { $0.0.0 >= 100 && $0.0.0 <= 10000 }.map { $0.0.1 - $0.1 }
            guard let lo = d.min(), let hi = d.max() else { return nil }
            return hi - lo
        }
        guard let before = spread(calibration.measuredDB), let after = spread(calibration.correctedDB) else { return "No curves" }
        return "Measured within \(dB(before)) of the target, corrected within \(dB(after)), 100 Hz to 10 kHz"
    }
}

/// Output inspector rows for speaker outputs: the calibration in use, its plot, and the way to measure again.
struct SpeakerCalibrationRows: View {
    @Binding var render: RenderSettings
    var session: ProjectSession
    @State private var speaker = 0

    var body: some View {
        if let calibration = render.speakerCalibration {
            Toggle("Speaker correction", isOn: Binding(get: { calibration.enabled }, set: { render.speakerCalibration?.enabled = $0 }))
                .help("Your speakers' measured correction: level, timing and tone, from the last calibration")
            Picker("Speaker", selection: $speaker) {
                Text("Left").tag(0)
                Text("Right").tag(1)
            }
            .pickerStyle(.segmented)
            .labelsHidden()
            CalibrationPlot(calibration: calibration, speaker: speaker, compact: true)
                .frame(height: 120)
                .opacity(calibration.enabled ? 1 : 0.5)
            Text(summary(calibration)).font(.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
            HStack {
                Button("Calibrate Again…", systemImage: "waveform.badge.mic") { session.isCalibratingSpeakers = true }
                Spacer()
                Button("Remove", role: .destructive) { render.speakerCalibration = nil }
                    .buttonStyle(.borderless)
            }
        } else {
            LabeledContent("Speaker correction") {
                Button("Calibrate Speakers…", systemImage: "waveform.badge.mic") { session.isCalibratingSpeakers = true }
                    .disabled(!SpeakerCalibrationAvailability.isAvailable)
            }
            Text(SpeakerCalibrationAvailability.isAvailable
                 ? "Measure your speakers with a microphone where you sit, and correct their level, timing and tone."
                 : SpeakerCalibrationAvailability.reason)
                .font(.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
        }
    }

    private func summary(_ c: SpeakerCalibration) -> String {
        var parts = ["\(c.qualityWord) measurement, \(c.recordings - c.rejectedRecordings) of \(c.recordings) positions kept"]
        if abs(c.alignmentMilliseconds) >= 0.05 {
            parts.append("\(c.alignmentMilliseconds > 0 ? "left" : "right") speaker delayed \(milliseconds(abs(c.alignmentMilliseconds)))")
        }
        let filters = c.speakers.prefix(2).map(\.filters.count).reduce(0, +)
        parts.append("\(filters) filters")
        if c.hasSubwoofer { parts.append(c.speakers.count > 2 && c.speakers[2].inverted ? "subwoofer inverted" : "subwoofer aligned") }
        return parts.joined(separator: ", ") + ". " + c.date.formatted(date: .abbreviated, time: .shortened) + "."
    }
}

enum SpeakerCalibrationAvailability {
    #if MARATHON_SPATIAL_LINKED
    static let isAvailable = true
    #else
    static let isAvailable = false
    #endif
    static let reason = "This build is not linked to the library, so it cannot measure speakers."
}

/// The speaker calibration assistant: set up, measure each position around the seat, see the result, apply it to the project.
struct SpeakerCalibrationSheet: View {
    @Binding var render: RenderSettings
    var session: ProjectSession
    @Environment(\.dismiss) private var dismiss
    @State private var subwoofer = false
    @State private var run: CalibrationRun?
    @State private var setupError: String?
    @State private var speaker = 0

    /// `run` is for previews and tests, which hand in one on a simulated room.
    init(render: Binding<RenderSettings>, session: ProjectSession, run: CalibrationRun? = nil) {
        _render = render
        self.session = session
        _run = State(initialValue: run)
    }

    var body: some View {
        VStack(alignment: .leading, spacing: Theme.Space.two) {
            header
            if let run {
                RunBody(run: run, render: $render, speaker: $speaker, close: close)
            } else {
                setup
            }
        }
        .padding(Theme.Space.three)
        .frame(width: 620)
        .frame(minHeight: 420, idealHeight: 560, maxHeight: 720)
        .onDisappear { run?.end() }
    }

    private var header: some View {
        HStack(alignment: .firstTextBaseline) {
            VStack(alignment: .leading, spacing: 2) {
                Text("Calibrate Speakers").font(.title2.bold())
                Text("Measures each speaker where you sit, then corrects its level, timing and tone.")
                    .font(.callout).foregroundStyle(.secondary)
            }
            Spacer()
        }
    }

    private var setup: some View {
        VStack(alignment: .leading, spacing: 12) {
            Form {
                Picker("Speakers", selection: $subwoofer) {
                    Text("Two speakers (2.0)").tag(false)
                    Text("Two speakers and a subwoofer (2.1)").tag(true)
                }
                LabeledContent("You need") {
                    Text("A microphone at your listening position, pointing up, at ear height. A measurement microphone is best; a headset or laptop microphone works for level and timing.")
                        .font(.callout).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
                }
                LabeledContent("It plays") {
                    Text("A loud sweep on each speaker in turn, for each of up to nine positions around your seat. Keep the room quiet.")
                        .font(.callout).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
                }
            }
            .formStyle(.grouped)
            .scrollDisabled(true)
            if let setupError {
                Label(setupError, systemImage: "exclamationmark.triangle").foregroundStyle(.red).font(.callout)
            }
            HStack {
                Button("Cancel", role: .cancel, action: close).keyboardShortcut(.cancelAction)
                Spacer()
                Button("Start", action: start).keyboardShortcut(.defaultAction).buttonStyle(.glassProminent)
                    .disabled(!SpeakerCalibrationAvailability.isAvailable)
            }
        }
    }

    private func start() {
        #if MARATHON_SPATIAL_LINKED
        guard let rate = MicrophoneCalibrationRecorder.inputSampleRate() else {
            setupError = "No microphone is connected. Connect one and try again."
            return
        }
        do {
            let calibrator = try SpeakerCalibrator(sampleRate: rate, channels: subwoofer ? 3 : 2)
            run = CalibrationRun(analyser: calibrator, recorder: MicrophoneCalibrationRecorder(), sounds: session.sounds)
        } catch {
            setupError = error.localizedDescription
        }
        #else
        setupError = SpeakerCalibrationAvailability.reason
        #endif
    }

    private func close() {
        run?.end()
        dismiss()
    }
}

/// The measuring and result steps, around one run.
private struct RunBody: View {
    var run: CalibrationRun
    @Binding var render: RenderSettings
    @Binding var speaker: Int
    var close: () -> Void

    var body: some View {
        @Bindable var run = run
        VStack(alignment: .leading, spacing: 12) {
            PositionStrip(run: run)
            status
            if let result = run.result {
                Picker("Speaker", selection: $speaker) {
                    Text("Left").tag(0)
                    Text("Right").tag(1)
                }
                .pickerStyle(.segmented)
                .labelsHidden()
                .frame(maxWidth: 200)
                CalibrationPlot(calibration: result, speaker: speaker)
                    .frame(minHeight: 160, idealHeight: 220, maxHeight: 260)
                ResultFacts(result: result)
            }
            Spacer(minLength: 0)
            HStack(spacing: 10) {
                Picker("Target", selection: $run.target) {
                    ForEach(CalibrationTarget.allCases) { Text($0.title).tag($0) }
                }
                .fixedSize()
                .disabled(run.isBusy)
                .help(run.target.summary)
                Spacer()
                Button("Measure Again") { run.redoLastPosition() }
                    .disabled(run.isBusy || run.takes.isEmpty)
                    .help("Forget the last position and measure it again")
                Button(run.takes.isEmpty ? "Measure First Position" : "Measure Next Position") { run.startMeasuring() }
                .disabled(!run.canMeasure)
                .keyboardShortcut("m", modifiers: [])
                Button("Analyse") { run.startAnalysis() }
                    .disabled(!run.canAnalyse)
            }
            HStack {
                Button("Cancel", role: .cancel, action: close).keyboardShortcut(.cancelAction)
                Spacer()
                Button("Apply to Project") {
                    if var result = run.result {
                        result.enabled = true
                        render.speakerCalibration = result
                    }
                    close()
                }
                .keyboardShortcut(.defaultAction)
                .buttonStyle(.glassProminent)
                .disabled(run.result == nil || run.isBusy)
            }
        }
    }

    @ViewBuilder private var status: some View {
        switch run.phase {
        case .ready where run.takes.isEmpty:
            Label("Put the microphone where your head is, then measure the first position.", systemImage: "mic")
        case .ready:
            Label(run.takes.count < 3
                  ? "Move the microphone about 20 cm and measure again. Three positions or more let the analysis drop a bad one."
                  : "Measure more positions, up to nine, or analyse now.", systemImage: "arrow.up.and.down.and.arrow.left.and.right")
        case .sweeping(let position):
            HStack(spacing: 8) {
                ProgressView().controlSize(.small)
                Text("Position \(position): playing the sweeps, about \(run.signalSeconds.formatted(.number.precision(.fractionLength(0)))) s. Keep quiet.")
            }
        case .reading(let position):
            HStack(spacing: 8) {
                ProgressView().controlSize(.small)
                Text("Position \(position): reading the recording.")
            }
        case .analysing:
            HStack(spacing: 8) {
                ProgressView().controlSize(.small)
                Text("Analysing.")
            }
        case .finished:
            Label("Done. Compare the curves, then apply the correction to the project.", systemImage: "checkmark.circle")
        case .failed(let message):
            Label(message, systemImage: "exclamationmark.triangle").foregroundStyle(.red)
        }
    }
}

/// Each measured position as a dot with its verdict, so a bad take is easy to spot and redo.
private struct PositionStrip: View {
    var run: CalibrationRun

    var body: some View {
        HStack(spacing: 6) {
            ForEach(0..<max(CalibrationRun.suggestedPositions, run.takes.count + (run.canMeasure ? 1 : 0)), id: \.self) { i in
                let take = run.takes.indices.contains(i) ? run.takes[i] : nil
                Image(systemName: take == nil ? "circle.dashed" : (take!.isReliable ? "checkmark.circle.fill" : "exclamationmark.circle.fill"))
                    .foregroundStyle(take == nil ? AnyShapeStyle(.tertiary) : AnyShapeStyle(take!.isReliable ? Color.green : Color.orange))
                    .help(take.map { "Position \(i + 1): \($0.verdict)" } ?? "Position \(i + 1): not measured")
                    .accessibilityLabel("Position \(i + 1)")
                    .accessibilityValue(take?.verdict ?? "Not measured")
            }
            if let last = run.takes.last {
                Text(last.verdict).font(.caption).foregroundStyle(.secondary).lineLimit(1)
            }
        }
        .font(.title3)
    }
}

private struct ResultFacts: View {
    var result: SpeakerCalibration

    var body: some View {
        Grid(alignment: .leading, horizontalSpacing: Theme.Space.two, verticalSpacing: Theme.Space.half) {
            GridRow {
                Text("Quality").foregroundStyle(.secondary)
                Text("\(result.qualityWord), \(result.quality.formatted(.percent.precision(.fractionLength(0)))) · \(dB(result.snrDB)) over the noise · positions agree within \(dB(result.consistencyDB, digits: 1))")
            }
            ForEach(Array(result.speakers.enumerated()), id: \.offset) { i, s in
                GridRow {
                    Text(["Left", "Right", "Subwoofer"][min(i, 2)]).foregroundStyle(.secondary)
                    Text(speakerLine(s)).monospacedDigit()
                }
            }
        }
        .font(.callout)
    }

    private func speakerLine(_ s: SpeakerChannelCorrection) -> String {
        var parts = [s.trimDB.formatted(.number.precision(.fractionLength(1)).sign(strategy: .always())) + " dB",
                     "delay " + milliseconds(s.delaySeconds * 1000)]
        if !s.filters.isEmpty { parts.append("\(s.filters.count) filters") }
        if s.inverted { parts.append("inverted") }
        return parts.joined(separator: " · ")
    }
}

/// "6 dB", "1.3 dB".
func dB(_ value: Double, digits: Int = 0) -> String { value.formatted(.number.precision(.fractionLength(digits))) + " dB" }
/// "0.42 ms".
func milliseconds(_ value: Double) -> String { value.formatted(.number.precision(.fractionLength(2))) + " ms" }
