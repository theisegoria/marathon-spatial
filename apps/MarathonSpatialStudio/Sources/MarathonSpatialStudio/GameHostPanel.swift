#if MARATHON_SPATIAL_LINKED
import AppKit
import Charts
import StudioKit
import StudioRender
import SwiftUI
import UniformTypeIdentifiers

/// The haptics and pad-speaker settings a game host reads from this project: simulation grips, failure precursors, the pad speaker
/// and the haptic mix. Each starts off (the library's default) and writes nothing to the file until it is turned on.
struct GameHostPanel: View {
    @Binding var settings: HapticFeelSettings
    @Binding var output: OutputMode
    /// The rendered project's sound, mono, for the radio preview; empty before a render.
    var sound: [Float]
    var sampleRate: Double
    var renderProject: () -> Void
    var alert: (String) -> Void
    var exported: () -> Void = {}

    var body: some View {
        VStack(alignment: .leading, spacing: Theme.Space.two) {
            VStack(alignment: .leading, spacing: Theme.Space.half) {
                Text("For the Game").font(.title2.bold())
                Text("What a game reads from this project. Only the haptic mix changes the take above; the rest is checked here against the library and saved for the host.")
                    .font(.callout).foregroundStyle(.secondary)
            }
            HostFeature(title: "Simulation grips", symbol: "hand.raised.fingers.spread",
                        summary: "Impacts, scrapes and rolls felt from the physics that made them, not from their sound.",
                        isOn: optionalToggle(\.simulationGrips, SimulationGripSettings())) {
                SimulationGripRows(grips: optionalBinding(\.simulationGrips, SimulationGripSettings()))
            }
            Divider()
            HostFeature(title: "Failure precursors", symbol: "exclamationmark.triangle",
                        summary: "Creaks, pings and groans in sound and grips as a structure nears its limit.",
                        isOn: optionalToggle(\.failurePrecursors, PrecursorSettings())) {
                PrecursorRows(precursors: optionalBinding(\.failurePrecursors, PrecursorSettings()))
            }
            Divider()
            HostFeature(title: "Pad speaker at the hand", symbol: "speaker.wave.2.bubble",
                        summary: "Radio, scanner and weapon mechanics from the controller's own speaker, placed at the hand.",
                        isOn: optionalToggle(\.padSpeaker, PadSpeakerSettings()),
                        badge: output.allowsPadSpeaker ? nil : "Speakers only") {
                PadSpeakerRows(pad: optionalBinding(\.padSpeaker, PadSpeakerSettings()), output: $output, sound: sound,
                               sampleRate: sampleRate, renderProject: renderProject, alert: alert, exported: exported)
            }
            Divider()
            HostFeature(title: "Haptic mix", symbol: "slider.vertical.3",
                        summary: "Bus volumes, mutes and priorities, as the game mixes its grips. This one shapes the take above.",
                        isOn: optionalToggle(\.hapticMix, HapticMixSettings())) {
                HapticMixRows(mix: optionalBinding(\.hapticMix, HapticMixSettings()), character: settings.character)
            }
        }
        .padding(Theme.Space.two)
        .glassPanel()
    }

    private func optionalToggle<T>(_ key: WritableKeyPath<HapticFeelSettings, T?>, _ fresh: T) -> Binding<Bool> {
        Binding(get: { settings[keyPath: key] != nil }, set: { settings[keyPath: key] = $0 ? (settings[keyPath: key] ?? fresh) : nil })
    }

    private func optionalBinding<T>(_ key: WritableKeyPath<HapticFeelSettings, T?>, _ fresh: T) -> Binding<T> {
        Binding(get: { settings[keyPath: key] ?? fresh }, set: { settings[keyPath: key] = $0 })
    }
}

/// A switch with a title and a line of summary; its controls appear when it is on.
private struct HostFeature<Content: View>: View {
    var title: String
    var symbol: String
    var summary: String
    @Binding var isOn: Bool
    var badge: String? = nil
    @ViewBuilder var content: () -> Content

    var body: some View {
        VStack(alignment: .leading, spacing: Theme.Space.oneHalf) {
            HStack(alignment: .firstTextBaseline, spacing: Theme.Space.one) {
                Image(systemName: symbol).foregroundStyle(Theme.accent).frame(width: 20)
                VStack(alignment: .leading, spacing: Theme.Space.hairline) {
                    HStack(spacing: Theme.Space.one) {
                        Text(title).font(.headline)
                        if let badge {
                            Text(badge)
                                .font(.caption.weight(.medium))
                                .padding(.horizontal, Theme.Space.one).padding(.vertical, Theme.Space.hairline)
                                .background(.fill.secondary, in: .capsule)
                                .accessibilityLabel("Applies on \(badge.lowercased())")
                        }
                    }
                    Text(summary).font(.callout).foregroundStyle(.secondary)
                }
                Spacer(minLength: Theme.Space.two)
                Toggle(title, isOn: $isOn)
                    .labelsHidden()
                    .toggleStyle(.switch)
                    .help(isOn ? "Turn off: the game uses its default" : "Turn on to edit and save these settings")
            }
            if isOn {
                content()
                    .padding(.leading, 28)
                    .transition(.opacity)
            }
        }
        .studioAnimation(value: isOn)
    }
}

/// A labelled slider row with a readout and a reset to the default, for a Grid.
private struct ValueRow: View {
    var title: String
    @Binding var value: Double
    var range: ClosedRange<Double>
    var standard: Double
    var format: (Double) -> String
    var help: String = ""

    var body: some View {
        GridRow {
            Text(title).gridColumnAlignment(.trailing)
            Slider(value: Binding(get: { min(range.upperBound, max(range.lowerBound, value)) }, set: { value = $0 }), in: range)
                .frame(width: 200)
                .accessibilityLabel(title)
                .accessibilityValue(format(value))
            Text(format(value)).monospacedDigit().foregroundStyle(.secondary)
                .frame(width: Theme.Readout.long, alignment: .trailing)
            Button("Reset \(title)", systemImage: "arrow.uturn.backward") { value = standard }
                .labelStyle(.iconOnly).buttonStyle(.borderless)
                .disabled(abs(value - standard) < 1e-9)
                .help("Back to \(format(standard))")
        }
        .help(help)
    }
}

private func fixed(_ digits: Int, _ unit: String = "") -> (Double) -> String {
    { $0.formatted(.number.precision(.fractionLength(digits))) + (unit.isEmpty ? "" : " \(unit)") }
}

private func fact(_ title: String, _ value: String) -> some View {
    VStack(alignment: .leading, spacing: Theme.Space.hairline) {
        Text(title).font(.caption).foregroundStyle(.secondary)
        Text(value).font(.callout.monospacedDigit())
    }
    .accessibilityElement(children: .combine)
}

// MARK: - D2 simulation grips

private struct SimulationGripRows: View {
    @Binding var grips: SimulationGripSettings
    @State private var advanced = false
    @State private var impulse = 2.0
    @State private var contactMs = 1.0
    @State private var bodyHz = 160.0

    var body: some View {
        let d = SimulationGripSettings()
        VStack(alignment: .leading, spacing: Theme.Space.oneHalf) {
            HStack(alignment: .top, spacing: Theme.Space.three) {
                Grid(alignment: .leading, horizontalSpacing: Theme.Space.oneHalf, verticalSpacing: Theme.Space.one) {
                    ValueRow(title: "Weighting", value: $grips.weighting, range: SimulationGripSettings.weightingRange,
                             standard: d.weighting, format: { $0.formatted(.percent.precision(.fractionLength(0))) },
                             help: "0 drives every frequency alike; 100 % follows the skin's equal-felt curve")
                    GridRow {
                        Text("Drive sets").gridColumnAlignment(.trailing)
                        Picker("Drive sets", selection: $grips.driveDomain) {
                            ForEach(GripDriveDomain.allCases) { Text($0.title).tag($0) }
                        }
                        .labelsHidden().pickerStyle(.segmented).fixedSize()
                        .help("Acceleration for a voice coil above its resonance (a DualSense grip); displacement below it")
                        .gridCellColumns(3)
                    }
                }
                GripCurveChart(grips: grips).frame(width: 300, height: 128)
            }
            DisclosureGroup("Advanced", isExpanded: $advanced) {
                VStack(alignment: .leading, spacing: Theme.Space.oneHalf) {
                    Grid(alignment: .leading, horizontalSpacing: Theme.Space.oneHalf, verticalSpacing: Theme.Space.one) {
                        ValueRow(title: "Boost cap", value: $grips.maxBoostDB, range: SimulationGripSettings.maxBoostRange,
                                 standard: d.maxBoostDB, format: fixed(0, "dB"), help: "The most the curve may raise a frequency over 250 Hz")
                        ValueRow(title: "Band top", value: $grips.bandTopHz, range: SimulationGripSettings.bandTopRange,
                                 standard: d.bandTopHz, format: fixed(0, "Hz"), help: "Nothing is synthesised above this; body modes above it are dropped")
                        ValueRow(title: "Full scale", value: $grips.fullScale, range: SimulationGripSettings.fullScaleRange,
                                 standard: d.fullScale, format: fixed(2), help: "Output amplitude of full strength at 250 Hz")
                        ValueRow(title: "Far hand keeps", value: $grips.farHandFloor, range: SimulationGripSettings.farHandFloorRange,
                                 standard: d.farHandFloor, format: { $0.formatted(.percent.precision(.fractionLength(0))) },
                                 help: "A contact panned to one side: the other hand keeps this share")
                    }
                    Text("Audition").font(.subheadline.weight(.semibold)).padding(.top, Theme.Space.half)
                    Grid(alignment: .leading, horizontalSpacing: Theme.Space.oneHalf, verticalSpacing: Theme.Space.one) {
                        ValueRow(title: "Impulse", value: $impulse, range: 0.05...20, standard: 2, format: fixed(2, "N·s"))
                        ValueRow(title: "Contact time", value: $contactMs, range: 0...10, standard: 1, format: fixed(1, "ms"),
                                 help: "0 lets the table's row choose the transient")
                        ValueRow(title: "Body mode", value: $bodyHz, range: 0...500, standard: 160, format: fixed(0, "Hz"),
                                 help: "The struck body's lowest mode; 0 for none")
                    }
                    GripAudition(grips: grips, impulse: impulse, contactSeconds: contactMs / 1000, bodyHz: bodyHz)
                }
                .padding(.top, Theme.Space.one)
            }
        }
    }
}

private struct GripCurveChart: View {
    var grips: SimulationGripSettings

    var body: some View {
        let points = (try? GameHapticsRender.gripCurve(grips)) ?? []
        Chart {
            ForEach(points, id: \.hz) { p in
                LineMark(x: .value("Frequency", p.hz), y: .value("dB", p.thresholdDB), series: .value("Curve", "Threshold"))
                    .foregroundStyle(Theme.Plot.measured)
                    .lineStyle(StrokeStyle(lineWidth: 1, dash: [3, 3]))
                LineMark(x: .value("Frequency", p.hz), y: .value("dB", p.inBand ? p.driveDB : -40), series: .value("Curve", "Drive"))
                    .foregroundStyle(Theme.Plot.result)
            }
            RuleMark(x: .value("Band top", grips.bandTopHz)).foregroundStyle(Theme.Plot.target.opacity(0.7))
        }
        .chartXScale(domain: 10...1000, type: .log)
        .chartYScale(domain: -40...40)
        .chartXAxis { AxisMarks(values: [10, 30, 100, 250, 1000]) { AxisGridLine(); AxisValueLabel() } }
        .chartYAxis { AxisMarks(values: [-40, -20, 0, 20, 40]) { AxisGridLine(); AxisValueLabel() } }
        .chartForegroundStyleScale(["Threshold": Theme.Plot.measured, "Drive": Theme.Plot.result])
        .chartLegend(position: .top, alignment: .leading)
        .accessibilityLabel("Skin threshold and the grips' drive gain from 10 Hz to 1 kHz, band top at \(Int(grips.bandTopHz)) hertz")
    }
}

private struct GripAudition: View {
    var grips: SimulationGripSettings
    var impulse: Double
    var contactSeconds: Double
    var bodyHz: Double

    var body: some View {
        let take = try? GameHapticsRender.gripImpact(grips, impulseNs: impulse, contactSeconds: contactSeconds, bodyHz: bodyHz, pan: -0.3)
        HStack(spacing: Theme.Space.three) {
            WaveStrip(samples: take?.left ?? [], tint: Theme.Plot.left).frame(width: 200, height: 36)
                .accessibilityLabel("Left hand")
            WaveStrip(samples: take?.right ?? [], tint: Theme.Plot.right).frame(width: 200, height: 36)
                .accessibilityLabel("Right hand")
            fact("Peak", (take?.peak).map { Double($0).formatted(.percent.precision(.fractionLength(0))) } ?? "–")
            fact("Pan", "30 % left")
        }
        .help("An impact on the generic row, rendered offline at 48 kHz. Nothing is played.")
    }
}

/// A small mirrored overview of a signal.
private struct WaveStrip: View {
    var samples: [Float]
    var tint: Color

    var body: some View {
        Canvas { context, size in
            let buckets = max(1, Int(size.width / 2))
            let levels = HapticTake.overview(samples, buckets: buckets)
            guard !levels.isEmpty else { return }
            let peak = max(levels.max() ?? 0, 1e-6)
            var path = Path()
            for (i, l) in levels.enumerated() {
                let x = CGFloat(i) * size.width / CGFloat(levels.count)
                let h = CGFloat(l / peak) * size.height / 2
                path.addRect(CGRect(x: x, y: size.height / 2 - h, width: max(1, size.width / CGFloat(levels.count) - 0.5), height: max(0.5, 2 * h)))
            }
            context.fill(path, with: .color(tint))
        }
        .background(.quaternary.opacity(0.4), in: .rect(cornerRadius: Theme.Radius.chip))
    }
}

// MARK: - D5 failure precursors

private struct PrecursorRows: View {
    @Binding var precursors: PrecursorSettings
    @State private var advanced = false
    @State private var voice = PrecursorVoice.creak

    var body: some View {
        let resolved = try? GameHapticsRender.resolve(precursors)
        let defaults = try? GameHapticsRender.defaults(precursors.material)
        let expectation = try? GameHapticsRender.expect(precursors)
        VStack(alignment: .leading, spacing: Theme.Space.oneHalf) {
            HStack(spacing: Theme.Space.oneHalf) {
                Picker("Material", selection: $precursors.material) {
                    ForEach(PrecursorMaterial.allCases) { Text($0.title).tag($0) }
                }
                .fixedSize()
                Spacer()
                Button("Reset to Material", systemImage: "arrow.uturn.backward") { precursors = precursors.resetToMaterial }
                    .disabled(!precursors.hasOverrides)
                    .help("Every rule back to \(precursors.material.title.lowercased())'s defaults; the preview load stays")
            }
            Text("Preview load").font(.subheadline.weight(.semibold))
            HStack(alignment: .top, spacing: Theme.Space.three) {
                Grid(alignment: .leading, horizontalSpacing: Theme.Space.oneHalf, verticalSpacing: Theme.Space.one) {
                    ValueRow(title: "Utilisation", value: $precursors.preview.utilisation, range: 0...1.2, standard: 0.8,
                             format: { $0.formatted(.percent.precision(.fractionLength(0))) }, help: "Load over capacity; past 100 % it is failing")
                    ValueRow(title: "Rising at", value: $precursors.preview.risePerSecond, range: 0...2, standard: 0.2,
                             format: fixed(2, "/s"))
                    ValueRow(title: "Yielded", value: $precursors.preview.yielded, range: 0...1, standard: 0,
                             format: { $0.formatted(.percent.precision(.fractionLength(0))) })
                    ValueRow(title: "Slip", value: $precursors.preview.slipMetresPerSecond, range: 0...0.5, standard: 0,
                             format: fixed(3, "m/s"))
                    GridRow {
                        Text("Carried in").gridColumnAlignment(.trailing)
                        Picker("Carried in", selection: $precursors.preview.compression) {
                            Text("Tension").tag(false)
                            Text("Compression").tag(true)
                        }
                        .labelsHidden().pickerStyle(.segmented).fixedSize()
                        .gridCellColumns(3)
                    }
                }
                UrgencyChart(precursors: precursors).frame(width: 260, height: 128)
            }
            if let expectation { ExpectationMeters(expectation: expectation) }
            DisclosureGroup("Advanced", isExpanded: $advanced) {
                if let resolved, let defaults {
                    PrecursorAdvanced(precursors: $precursors, voice: $voice, resolved: resolved, defaults: defaults)
                        .padding(.top, Theme.Space.one)
                }
            }
        }
    }
}

private struct ExpectationMeters: View {
    var expectation: GameHapticsRender.Expectation

    var body: some View {
        HStack(alignment: .bottom, spacing: Theme.Space.two) {
            ForEach(PrecursorVoice.allCases) { v in
                let level = expectation.intensity[v.rawValue], rate = expectation.rateHz[v.rawValue]
                VStack(spacing: Theme.Space.half) {
                    ZStack(alignment: .bottom) {
                        RoundedRectangle(cornerRadius: 3).fill(.quaternary)
                        RoundedRectangle(cornerRadius: 3).fill(Theme.Meter.level)
                            .frame(height: 44 * min(1, max(0, level)))
                    }
                    .frame(width: 14, height: 44)
                    Text(v.title).font(.caption2)
                    Text(rate.formatted(.number.precision(.fractionLength(1))) + "/s").font(.caption2.monospacedDigit()).foregroundStyle(.secondary)
                }
                .accessibilityElement(children: .ignore)
                .accessibilityLabel("\(v.title): \(rate.formatted(.number.precision(.fractionLength(1)))) per second, level \(Int((level * 100).rounded())) percent")
            }
            Divider().frame(height: 60)
            fact("Groan", expectation.groanHz.formatted(.number.precision(.fractionLength(0))) + " Hz")
            VStack(alignment: .leading, spacing: Theme.Space.hairline) {
                Text("Urgency").font(.caption).foregroundStyle(.secondary)
                Gauge(value: min(1, max(0, expectation.urgency))) { EmptyView() }
                    .gaugeStyle(.linearCapacity)
                    .tint(expectation.urgency > 0.75 ? Theme.Meter.over : Theme.accent)
                    .frame(width: 120)
                Text(expectation.urgency.formatted(.percent.precision(.fractionLength(0)))).font(.callout.monospacedDigit())
            }
            .accessibilityElement(children: .combine)
        }
    }
}

private struct UrgencyChart: View {
    var precursors: PrecursorSettings

    var body: some View {
        let curve = (try? GameHapticsRender.urgencyCurve(precursors)) ?? []
        Chart {
            ForEach(curve, id: \.utilisation) { p in
                AreaMark(x: .value("Utilisation", p.utilisation), y: .value("Urgency", p.urgency))
                    .foregroundStyle(Theme.accent.opacity(0.18))
                LineMark(x: .value("Utilisation", p.utilisation), y: .value("Urgency", p.urgency))
                    .foregroundStyle(Theme.Plot.result)
            }
            RuleMark(x: .value("Now", precursors.preview.utilisation)).foregroundStyle(Theme.Plot.target)
            RuleMark(x: .value("Rated", 1.0)).foregroundStyle(.secondary.opacity(0.5)).lineStyle(StrokeStyle(lineWidth: 1, dash: [3, 3]))
        }
        .chartXScale(domain: 0...1.2)
        .chartYScale(domain: 0...1)
        .chartXAxis { AxisMarks(values: [0, 0.5, 1.0]) { AxisGridLine(); AxisValueLabel() } }
        .chartYAxis { AxisMarks(values: [0, 0.5, 1]) { AxisGridLine(); AxisValueLabel() } }
        .accessibilityLabel("Urgency against utilisation, with the preview load marked")
    }
}

private struct PrecursorAdvanced: View {
    @Binding var precursors: PrecursorSettings
    @Binding var voice: PrecursorVoice
    var resolved: GameHapticsRender.ResolvedPrecursor
    var defaults: GameHapticsRender.ResolvedPrecursor

    var body: some View {
        let r = resolved.voices[voice.rawValue], d = defaults.voices[voice.rawValue]
        VStack(alignment: .leading, spacing: Theme.Space.oneHalf) {
            Picker("Voice", selection: $voice) {
                ForEach(PrecursorVoice.allCases) { Text($0.title).tag($0) }
            }
            .pickerStyle(.segmented).fixedSize()
            Text(voice.summary).font(.callout).foregroundStyle(.secondary)
            Grid(alignment: .leading, horizontalSpacing: Theme.Space.oneHalf, verticalSpacing: Theme.Space.one) {
                ValueRow(title: "Weight", value: voiceField(\.weight, r.weight, d.weight), range: PrecursorVoiceOverride.weightRange,
                         standard: d.weight, format: fixed(2), help: "Scales this voice's rate and level")
                ValueRow(title: "Onset", value: voiceField(\.onset, r.onset, d.onset), range: PrecursorVoiceOverride.onsetRange,
                         standard: d.onset, format: { $0.formatted(.percent.precision(.fractionLength(0))) },
                         help: "The utilisation where it begins")
                ValueRow(title: "Most often", value: voiceField(\.maxRateHz, r.maxRateHz, d.maxRateHz), range: PrecursorVoiceOverride.maxRateRange,
                         standard: d.maxRateHz, format: fixed(1, "/s"), help: "Events per second at full drive")
                ValueRow(title: "From slip", value: voiceField(\.slipShare, r.slipShare, d.slipShare), range: PrecursorVoiceOverride.shareRange,
                         standard: d.slipShare, format: fixed(2), help: "Rate per unit of slip speed, as a share of the most often")
                ValueRow(title: "From yield", value: voiceField(\.yieldShare, r.yieldShare, d.yieldShare), range: PrecursorVoiceOverride.shareRange,
                         standard: d.yieldShare, format: fixed(2), help: "Rate per unit of yield growth, as a share of the most often")
                ValueRow(title: "Length", value: voiceField(\.durationSeconds, r.durationSeconds, d.durationSeconds), range: PrecursorVoiceOverride.durationRange,
                         standard: d.durationSeconds, format: { ($0 * 1000).formatted(.number.precision(.fractionLength(0))) + " ms" })
            }
            Toggle("Synthesise this voice's sound", isOn: Binding(
                get: { r.synthesised },
                set: { on in
                    var o = precursors.voice(voice)
                    o.synthesised = on == d.synthesised ? nil : on
                    precursors.setVoice(voice, o)
                }))
                .help("Off: the grips still feel it, and the game plays a recording for its sound")
            Divider()
            Text("Whole element").font(.subheadline.weight(.semibold))
            Grid(alignment: .leading, horizontalSpacing: Theme.Space.oneHalf, verticalSpacing: Theme.Space.one) {
                ValueRow(title: "Creep share", value: field(\.holdShare, resolved.holdShare, defaults.holdShare), range: PrecursorSettings.shareRange,
                         standard: defaults.holdShare, format: fixed(2), help: "How much continues at a constant load")
                ValueRow(title: "Felicity", value: field(\.felicity, resolved.felicity, defaults.felicity), range: PrecursorSettings.shareRange,
                         standard: defaults.felicity, format: fixed(2), help: "How far full damage lowers every onset")
                ValueRow(title: "Member mode", value: field(\.memberFrequencyHz, resolved.memberFrequencyHz, defaults.memberFrequencyHz), range: 5...500,
                         standard: defaults.memberFrequencyHz, format: fixed(0, "Hz"), help: "The groan: the member's first mode")
                ValueRow(title: "Body resonance", value: field(\.bodyFrequencyHz, resolved.bodyFrequencyHz, defaults.bodyFrequencyHz), range: 50...8000,
                         standard: defaults.bodyFrequencyHz, format: fixed(0, "Hz"), help: "Creak and ping: the part that sounds")
                ValueRow(title: "Sound level", value: field(\.audioGain, resolved.audioGain, defaults.audioGain), range: PrecursorSettings.gainRange,
                         standard: defaults.audioGain, format: fixed(2))
                ValueRow(title: "Grip level", value: field(\.hapticGain, resolved.hapticGain, defaults.hapticGain), range: PrecursorSettings.gainRange,
                         standard: defaults.hapticGain, format: fixed(2))
            }
        }
    }

    /// Writes nil when the value returns to the material's default, so the file keeps only real edits.
    private func voiceField(_ key: WritableKeyPath<PrecursorVoiceOverride, Double?>, _ current: Double, _ standard: Double) -> Binding<Double> {
        Binding(get: { current }, set: { value in
            var o = precursors.voice(voice)
            o[keyPath: key] = abs(value - standard) < 1e-6 ? nil : value
            precursors.setVoice(voice, o)
        })
    }

    private func field(_ key: WritableKeyPath<PrecursorSettings, Double?>, _ current: Double, _ standard: Double) -> Binding<Double> {
        Binding(get: { current }, set: { value in precursors[keyPath: key] = abs(value - standard) < 1e-6 ? nil : value })
    }
}

// MARK: - D6 pad speaker

private struct PadSpeakerRows: View {
    @Binding var pad: PadSpeakerSettings
    @Binding var output: OutputMode
    var sound: [Float]
    var sampleRate: Double
    var renderProject: () -> Void
    var alert: (String) -> Void
    var exported: () -> Void
    @State private var advanced = false

    var body: some View {
        let d = PadSpeakerSettings()
        VStack(alignment: .leading, spacing: Theme.Space.oneHalf) {
            if !output.allowsPadSpeaker {
                HStack(alignment: .firstTextBaseline, spacing: Theme.Space.one) {
                    Image(systemName: "headphones").foregroundStyle(.secondary)
                    Text("This project listens on \(output.title). There the game folds pad sounds back into the main mix, at the hand, and the pad speaker stays silent.")
                        .font(.callout).foregroundStyle(.secondary)
                        .fixedSize(horizontal: false, vertical: true)
                    Spacer(minLength: Theme.Space.one)
                    Button("Use Speakers") { output = .stereo }
                        .help("Switch this project's output to two speakers, where the pad speaker plays")
                }
                .padding(Theme.Space.oneHalf)
                .background(.quaternary.opacity(0.5), in: .rect(cornerRadius: Theme.Radius.control))
            }
            Text("Where the pad rests, from the eye").font(.subheadline.weight(.semibold))
            Grid(alignment: .leading, horizontalSpacing: Theme.Space.oneHalf, verticalSpacing: Theme.Space.one) {
                ValueRow(title: "Ahead", value: $pad.handForward, range: PadSpeakerSettings.offsetRange, standard: d.handForward,
                         format: fixed(2, "m"))
                ValueRow(title: "Below", value: $pad.handDown, range: PadSpeakerSettings.offsetRange, standard: d.handDown,
                         format: fixed(2, "m"))
                ValueRow(title: "Right", value: $pad.handRight, range: PadSpeakerSettings.offsetRange, standard: d.handRight,
                         format: fixed(2, "m"))
            }
            .opacity(output.allowsPadSpeaker ? 1 : 0.6)
            DisclosureGroup("Radio voice", isExpanded: $advanced) {
                RadioVoiceRows(radio: $pad.radio, sound: sound, sampleRate: sampleRate, renderProject: renderProject, alert: alert,
                               exported: exported)
                    .padding(.top, Theme.Space.one)
            }
        }
    }
}

private struct RadioVoiceRows: View {
    @Binding var radio: RadioVoiceSettings
    var sound: [Float]
    var sampleRate: Double
    var renderProject: () -> Void
    var alert: (String) -> Void
    var exported: () -> Void

    var body: some View {
        let d = RadioVoiceSettings()
        VStack(alignment: .leading, spacing: Theme.Space.oneHalf) {
            HStack(alignment: .top, spacing: Theme.Space.three) {
                Grid(alignment: .leading, horizontalSpacing: Theme.Space.oneHalf, verticalSpacing: Theme.Space.one) {
                    ValueRow(title: "Band low", value: $radio.lowHz, range: RadioVoiceSettings.lowRange, standard: d.lowHz, format: fixed(0, "Hz"))
                    ValueRow(title: "Band high", value: $radio.highHz, range: RadioVoiceSettings.highRange, standard: d.highHz, format: fixed(0, "Hz"))
                    ValueRow(title: "Drive", value: $radio.drive, range: RadioVoiceSettings.driveRange, standard: d.drive, format: fixed(1))
                    ValueRow(title: "Distortion", value: $radio.distortion, range: RadioVoiceSettings.shareRange, standard: d.distortion,
                             format: { $0.formatted(.percent.precision(.fractionLength(0))) })
                    ValueRow(title: "Hiss", value: $radio.hissDB, range: RadioVoiceSettings.noiseRange, standard: d.hissDB, format: fixed(0, "dB"))
                    ValueRow(title: "Squelch", value: $radio.squelchDB, range: RadioVoiceSettings.noiseRange, standard: d.squelchDB, format: fixed(0, "dB"))
                    ValueRow(title: "Opening burst", value: $radio.squelchOpenMs, range: RadioVoiceSettings.burstRange, standard: d.squelchOpenMs, format: fixed(0, "ms"))
                    ValueRow(title: "Closing tail", value: $radio.squelchCloseMs, range: RadioVoiceSettings.burstRange, standard: d.squelchCloseMs, format: fixed(0, "ms"))
                    ValueRow(title: "Output", value: $radio.outputGain, range: RadioVoiceSettings.gainRange, standard: d.outputGain, format: fixed(2))
                }
                RadioResponseChart(radio: radio).frame(width: 260, height: 128)
            }
            HStack(spacing: Theme.Space.oneHalf) {
                if sound.isEmpty {
                    Text("Render the project to voice its sound as a radio line.").font(.callout).foregroundStyle(.secondary)
                    Button("Feel This Project", systemImage: "waveform.badge.magnifyingglass", action: renderProject)
                } else {
                    Button("Export Radio Preview…", systemImage: "square.and.arrow.up") { export() }
                        .help("The rendered sound, voiced as a radio line and written to a WAV file. Nothing is played.")
                }
            }
        }
    }

    private func export() {
        let panel = NSSavePanel()
        panel.allowedContentTypes = [.wav]
        panel.nameFieldStringValue = "Radio preview.wav"
        guard panel.runModal() == .OK, let url = panel.url else { return }
        do {
            let voiced = try GameHapticsRender.radioVoice(sound, sampleRate: sampleRate, radio)
            let writer = try WAVWriter(url: url, format: .float32, sampleRate: Int(sampleRate), channels: 1)
            try voiced.withUnsafeBufferPointer { try writer.append($0) }
            _ = try writer.finish()
            exported()
        } catch {
            alert(error.localizedDescription)
        }
    }
}

private struct RadioResponseChart: View {
    var radio: RadioVoiceSettings

    var body: some View {
        let response = (try? GameHapticsRender.radioResponse(radio)) ?? []
        Chart {
            ForEach(response, id: \.hz) { p in
                LineMark(x: .value("Frequency", p.hz), y: .value("dB", max(-48, p.db))).foregroundStyle(Theme.Plot.result)
            }
        }
        .chartXScale(domain: 50...16000, type: .log)
        .chartYScale(domain: -48...6)
        .chartXAxis { AxisMarks(values: [100, 300, 1000, 3000, 10000]) { AxisGridLine(); AxisValueLabel() } }
        .chartYAxis { AxisMarks(values: [-48, -24, 0]) { AxisGridLine(); AxisValueLabel() } }
        .accessibilityLabel("Radio band response from \(Int(radio.lowHz)) to \(Int(radio.highHz)) hertz")
    }
}

// MARK: - D7 haptic mix

private struct HapticMixRows: View {
    @Binding var mix: HapticMixSettings
    var character: HapticCharacter
    @State private var advanced = false
    @State private var loud = HapticBus.weapons

    var body: some View {
        let gains = (try? GameHapticsRender.restingGains(mix)) ?? [:]
        VStack(alignment: .leading, spacing: Theme.Space.oneHalf) {
            if let bus = character.bus {
                Label("This project's sound (\(character.title.lowercased())) plays on \(bus.title).", systemImage: "arrow.turn.down.right")
                    .font(.callout).foregroundStyle(.secondary)
            } else {
                Label("\(character.title) never reaches the grips, so the mix does not change the take.", systemImage: "speaker.slash")
                    .font(.callout).foregroundStyle(.secondary)
            }
            Grid(alignment: .leading, horizontalSpacing: Theme.Space.oneHalf, verticalSpacing: Theme.Space.one) {
                GridRow {
                    Text("Bus").font(.caption).foregroundStyle(.secondary)
                    Text("Volume").font(.caption).foregroundStyle(.secondary)
                    Text("").gridCellUnsizedAxes(.horizontal)
                    Text("Mute").font(.caption).foregroundStyle(.secondary)
                    Text("Priority").font(.caption).foregroundStyle(.secondary)
                    Text("At rest").font(.caption).foregroundStyle(.secondary)
                }
                ForEach(HapticBus.allCases) { bus in
                    busRow(bus, gain: gains[bus] ?? 1, isProjectBus: bus == character.bus)
                }
            }
            DisclosureGroup("Advanced", isExpanded: $advanced) {
                VStack(alignment: .leading, spacing: Theme.Space.oneHalf) {
                    Grid(alignment: .leading, horizontalSpacing: Theme.Space.oneHalf, verticalSpacing: Theme.Space.one) {
                        ValueRow(title: "Priority duck", value: $mix.priorityDuckDB, range: HapticMixSettings.duckRange, standard: 0,
                                 format: { $0 == 0 ? "Off" : $0.formatted(.number.precision(.fractionLength(0))) + " dB" },
                                 help: "A playing bus lowers every bus of lower priority by this much; 0 is off")
                        ValueRow(title: "Engages at", value: $mix.priorityThresholdDB, range: HapticMixSettings.thresholdRange, standard: -40,
                                 format: fixed(0, "dB"), help: "The level a bus must reach to duck the others")
                    }
                    DuckPreview(mix: mix, loud: $loud)
                }
                .padding(.top, Theme.Space.one)
            }
            HStack {
                Spacer()
                Button("Reset Buses", systemImage: "arrow.uturn.backward") { mix.buses = [:] }
                    .disabled(mix.buses.isEmpty)
            }
        }
    }

    @ViewBuilder private func busRow(_ bus: HapticBus, gain: Double, isProjectBus: Bool) -> some View {
        GridRow {
            Label(bus.title, systemImage: bus.symbol)
                .fontWeight(isProjectBus ? .semibold : .regular)
                .foregroundStyle(isProjectBus ? Theme.accent : .primary)
                .help(bus.summary)
            Slider(value: Binding(get: { mix.volumeDB(bus) }, set: { value in
                var e = mix.bus(bus); e.volumeDB = abs(value) < 0.05 ? nil : value; mix.setBus(bus, e)
            }), in: HapticBusSetting.volumeRange)
                .frame(width: 220)
                .disabled(mix.isMuted(bus))
                .accessibilityLabel("\(bus.title) volume")
            Text(mix.volumeDB(bus).formatted(.number.precision(.fractionLength(1))) + " dB")
                .monospacedDigit().foregroundStyle(.secondary).frame(width: Theme.Readout.long, alignment: .trailing)
            Toggle("Mute \(bus.title)", isOn: Binding(get: { mix.isMuted(bus) }, set: { on in
                var e = mix.bus(bus); e.muted = on ? true : nil; mix.setBus(bus, e)
            }))
                .labelsHidden().toggleStyle(.checkbox)
            Stepper(value: Binding(get: { mix.priority(bus) }, set: { value in
                var e = mix.bus(bus); e.priority = value == bus.defaultPriority ? nil : value; mix.setBus(bus, e)
            }), in: HapticBusSetting.priorityRange, step: 10) {
                Text("\(mix.priority(bus))").monospacedDigit().frame(width: Theme.Readout.short, alignment: .trailing)
            }
            .accessibilityLabel("\(bus.title) priority")
            .accessibilityValue("\(mix.priority(bus))")
            Text(gain == 0 ? "Silent" : "×" + gain.formatted(.number.precision(.fractionLength(2))))
                .monospacedDigit().foregroundStyle(.secondary).frame(width: Theme.Readout.medium, alignment: .trailing)
        }
    }
}

private struct DuckPreview: View {
    var mix: HapticMixSettings
    @Binding var loud: HapticBus

    var body: some View {
        let ducks = (try? GameHapticsRender.duckWhilePlaying(mix, source: loud)) ?? [:]
        VStack(alignment: .leading, spacing: Theme.Space.one) {
            HStack(spacing: Theme.Space.one) {
                Text("While")
                Picker("Loud bus", selection: $loud) {
                    ForEach(HapticBus.allCases) { Text($0.title).tag($0) }
                }
                .labelsHidden().fixedSize()
                Text("plays at full level, the others duck by:")
            }
            .font(.callout)
            HStack(spacing: Theme.Space.three) {
                ForEach(HapticBus.allCases.filter { $0 != loud }) { bus in
                    let db = ducks[bus] ?? 0
                    fact(bus.title, db > -0.05 ? "0 dB" : db.formatted(.number.precision(.fractionLength(1))) + " dB")
                }
            }
        }
        .help("The default duck rules and the priority duck together, after half a second, from the library's mix")
    }
}
#endif
