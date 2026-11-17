import StudioKit
import SwiftUI

/// "Set Up Listening": a few plain questions that tune the project's output to what the listener actually hears it on.
/// Nothing is written to the project until Done; Escape leaves it as it was.
struct ListeningSetupSheet: View {
    @Binding var project: SpatialProject
    /// Called after Done when the listener asked for Find My HRTF; the caller opens it once this sheet has gone.
    var onFinish: (_ findHRTF: Bool) -> Void
    @Environment(\.dismiss) private var dismiss
    @State private var setup: ListeningSetup
    @State private var step = ListeningSetupStep.device

    init(project: Binding<SpatialProject>, onFinish: @escaping (_ findHRTF: Bool) -> Void) {
        _project = project
        self.onFinish = onFinish
        _setup = State(initialValue: ListeningSetup(render: project.wrappedValue.render))
    }

    private var steps: [ListeningSetupStep] { setup.steps }
    private var index: Int { steps.firstIndex(of: step) ?? 0 }
    private var isLast: Bool { index == steps.count - 1 }

    var body: some View {
        VStack(alignment: .leading, spacing: 20) {
            HStack(alignment: .center) {
                Label("Set Up Listening", systemImage: "ear.badge.waveform")
                    .font(.headline)
                    .foregroundStyle(.secondary)
                Spacer()
                ProgressDots(count: steps.count, current: index)
            }
            Group {
                switch step {
                case .device: devicePage
                case .headWidth: headWidthPage
                case .extras: extrasPage
                case .summary: summaryPage
                }
            }
            .frame(maxWidth: .infinity, minHeight: 300, alignment: .topLeading)
            .transition(.asymmetric(insertion: .move(edge: .trailing).combined(with: .opacity),
                                    removal: .move(edge: .leading).combined(with: .opacity)))
            .id(step)
            footer
        }
        .padding(28)
        .frame(width: 600)
        .animation(.smooth(duration: 0.3), value: step)
        .onChange(of: setup.device) {
            // Changing the device can drop pages; never strand the assistant on one that no longer exists.
            if !steps.contains(step) { step = .device }
        }
    }

    // MARK: Pages

    private var devicePage: some View {
        VStack(alignment: .leading, spacing: 16) {
            title("What are you listening on?", "Pick what's on your ears or on your desk right now. You can change it any time.")
            LazyVGrid(columns: [GridItem(.flexible(), spacing: 12), GridItem(.flexible(), spacing: 12)], spacing: 12) {
                ForEach(ListeningDevice.allCases) { device in
                    ChoiceCard(title: device.title, symbol: device.symbol, detail: device.summary, selected: setup.device == device) {
                        setup.device = device
                    }
                }
            }
            if setup.device == .speakers3D {
                VStack(alignment: .leading, spacing: 8) {
                    Text("Which speakers?").font(.headline)
                    HStack(spacing: 12) {
                        ForEach(SpeakerPlacement.allCases) { placement in
                            ChoiceCard(title: placement.title, symbol: placement.symbol, detail: placement.summary,
                                       selected: setup.placement == placement, compact: true) {
                                setup.placement = placement
                            }
                        }
                    }
                }
                .transition(.opacity)
            }
        }
        .animation(.smooth(duration: 0.25), value: setup.device)
    }

    private var headWidthPage: some View {
        let width = Binding(get: { setup.headWidthMetres ?? ListeningSetup.averageHeadWidth },
                            set: { setup.headWidthMetres = $0 })
        return VStack(alignment: .leading, spacing: 18) {
            title("How wide is your head?",
                  "A sound to your left reaches your left ear a moment before your right. That moment depends on the width of your head, so getting it close makes directions sharper.")
            HStack(spacing: 14) {
                Image(systemName: "person.crop.circle")
                    .font(.system(size: 44, weight: .light))
                    .foregroundStyle(.tint)
                    .accessibilityHidden(true)
                VStack(alignment: .leading, spacing: 6) {
                    Toggle("Use an average head", isOn: Binding(get: { setup.headWidthMetres == nil },
                                                                set: { setup.headWidthMetres = $0 ? nil : ListeningSetup.averageHeadWidth }))
                    HStack {
                        Slider(value: width, in: ListeningSetup.headWidthRange, step: 0.005) {
                            Text("Head width")
                        } minimumValueLabel: {
                            Text("Narrow").font(.caption)
                        } maximumValueLabel: {
                            Text("Wide").font(.caption)
                        }
                        .disabled(setup.headWidthMetres == nil)
                        .accessibilityValue("\(Int((width.wrappedValue * 100).rounded())) centimetres")
                        Text("\(Int((width.wrappedValue * 100).rounded())) cm")
                            .font(.title3.monospacedDigit())
                            .frame(width: 60, alignment: .trailing)
                            .foregroundStyle(setup.headWidthMetres == nil ? .secondary : .primary)
                    }
                }
            }
            .padding(16)
            .glassPanel()
            Label("To measure: hold a ruler across your face from the top of one ear to the other. Most adults are 14 to 16 cm.",
                  systemImage: "ruler")
                .font(.callout)
                .foregroundStyle(.secondary)
        }
    }

    private var extrasPage: some View {
        VStack(alignment: .leading, spacing: 18) {
            title("Make it yours", "Optional, but worth a couple of minutes.")
            VStack(alignment: .leading, spacing: 10) {
                Toggle(isOn: $setup.findHRTF) {
                    VStack(alignment: .leading, spacing: 2) {
                        Label("Find My HRTF", systemImage: "ear").font(.headline)
                        Text("A short listening test: you hear a few sounds and say where they came from, and the studio picks the ears that suit you best.")
                            .font(.callout)
                            .foregroundStyle(.secondary)
                    }
                }
                .toggleStyle(.switch)
            }
            .padding(16)
            .glassPanel()
            if setup.device == .speakers3D {
                VStack(alignment: .leading, spacing: 10) {
                    Label("Where I sit", systemImage: "chair.lounge").font(.headline)
                    Text("3D speakers work best with your head on the line between them. If you sit off to one side, say how far.")
                        .font(.callout)
                        .foregroundStyle(.secondary)
                    HStack {
                        Slider(value: $setup.seatOffsetMetres, in: ListeningSetup.seatRange, step: 0.01) {
                            Text("Seat position")
                        } minimumValueLabel: {
                            Text("Left").font(.caption)
                        } maximumValueLabel: {
                            Text("Right").font(.caption)
                        }
                        .accessibilityValue(seatText)
                        Text(seatText)
                            .font(.callout.monospacedDigit())
                            .frame(width: 110, alignment: .trailing)
                        Button("Centre") { setup.seatOffsetMetres = 0 }
                            .buttonStyle(.glass)
                            .disabled(abs(setup.seatOffsetMetres) < 0.005)
                    }
                }
                .padding(16)
                .glassPanel()
            }
        }
    }

    private var summaryPage: some View {
        VStack(alignment: .leading, spacing: 18) {
            HStack(spacing: 14) {
                Image(systemName: setup.device.symbol)
                    .font(.system(size: 40, weight: .light))
                    .foregroundStyle(.tint)
                    .frame(width: 64, height: 64)
                    .glassEffect(.regular.tint(.accentColor.opacity(0.25)), in: .circle)
                    .accessibilityHidden(true)
                title("You're all set", "Here's what the studio will do.")
            }
            VStack(alignment: .leading, spacing: 10) {
                ForEach(setup.summaryLines, id: \.self) { line in
                    Label(line, systemImage: "checkmark.circle.fill")
                        .symbolRenderingMode(.hierarchical)
                }
            }
            .padding(16)
            .frame(maxWidth: .infinity, alignment: .leading)
            .glassPanel()
            Text("Run this again from the Marathon Spatial Studio menu, or the ear button in the toolbar.")
                .font(.callout)
                .foregroundStyle(.secondary)
        }
    }

    // MARK: Pieces

    private func title(_ heading: String, _ detail: String) -> some View {
        VStack(alignment: .leading, spacing: 6) {
            Text(heading).font(.title.bold()).accessibilityAddTraits(.isHeader)
            Text(detail).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
        }
    }

    private var seatText: String {
        let cm = Int((abs(setup.seatOffsetMetres) * 100).rounded())
        return cm == 0 ? "In the middle" : "\(cm) cm \(setup.seatOffsetMetres < 0 ? "left" : "right")"
    }

    private var footer: some View {
        HStack {
            Button("Not Now") { dismiss() }
                .keyboardShortcut(.cancelAction)
                .help("Close without changing anything")
            Spacer()
            GlassEffectContainer(spacing: 10) {
                HStack(spacing: 10) {
                    if index > 0 {
                        Button("Back", systemImage: "chevron.left") { step = steps[index - 1] }
                            .buttonStyle(.glass)
                    }
                    if isLast {
                        Button("Done", systemImage: "checkmark") { finish() }
                            .buttonStyle(.glassProminent)
                            .keyboardShortcut(.defaultAction)
                    } else {
                        Button("Continue", systemImage: "chevron.right") { step = steps[index + 1] }
                            .buttonStyle(.glassProminent)
                            .keyboardShortcut(.defaultAction)
                    }
                }
            }
        }
        .controlSize(.large)
    }

    private func finish() {
        setup.apply(to: &project.render)
        let findHRTF = setup.opensHRTFFit
        dismiss()
        onFinish(findHRTF)
    }
}

/// One choice on a page: a large glass tile with a symbol, a name and a line of explanation.
private struct ChoiceCard: View {
    var title: String
    var symbol: String
    var detail: String
    var selected: Bool
    var compact = false
    var action: () -> Void

    var body: some View {
        Button(action: action) {
            HStack(alignment: .top, spacing: 12) {
                Image(systemName: symbol)
                    .font(.system(size: compact ? 22 : 28, weight: .regular))
                    .frame(width: compact ? 30 : 38)
                    .foregroundStyle(selected ? AnyShapeStyle(.tint) : AnyShapeStyle(.secondary))
                VStack(alignment: .leading, spacing: 3) {
                    Text(title).font(.headline)
                    Text(detail)
                        .font(.callout)
                        .foregroundStyle(.secondary)
                        .multilineTextAlignment(.leading)
                        .fixedSize(horizontal: false, vertical: true)
                }
                Spacer(minLength: 0)
                if selected {
                    Image(systemName: "checkmark.circle.fill").foregroundStyle(.tint)
                }
            }
            .padding(14)
            .frame(maxWidth: .infinity, alignment: .leading)
            .contentShape(.rect(cornerRadius: 16))
        }
        .buttonStyle(.plain)
        .glassEffect(selected ? .regular.tint(.accentColor.opacity(0.22)).interactive() : .regular.interactive(), in: .rect(cornerRadius: 16))
        .accessibilityElement(children: .combine)
        .accessibilityAddTraits(selected ? [.isButton, .isSelected] : .isButton)
    }
}

/// Where the assistant is: one dot per page, the current one long.
private struct ProgressDots: View {
    var count: Int
    var current: Int

    var body: some View {
        HStack(spacing: 6) {
            ForEach(0..<count, id: \.self) { i in
                Capsule()
                    .fill(i == current ? AnyShapeStyle(.tint) : AnyShapeStyle(.quaternary))
                    .frame(width: i == current ? 18 : 7, height: 7)
            }
        }
        .animation(.smooth(duration: 0.25), value: current)
        .accessibilityElement(children: .ignore)
        .accessibilityLabel("Step \(current + 1) of \(count)")
    }
}
