import StudioKit
import SwiftUI

extension ListeningSide {
    /// Processed in the accent colour, Reference in amber: told apart by letter and word as well, never by colour alone.
    var tint: Color { self == .processed ? .accentColor : .orange }
    var symbol: String { self == .processed ? "wand.and.stars" : "waveform" }
}

/// The toolbar's A/B switch: two halves, the live one lit, with ⌘B to flip while playing.
struct ABCompareControl: View {
    var session: ProjectSession

    var body: some View {
        let live = session.listening
        let target = session.listeningTarget
        HStack(spacing: 2) {
            ForEach(ListeningSide.allCases) { side in
                let lit = live == side
                Button {
                    if target != side { session.toggleCompare() }
                } label: {
                    HStack(spacing: 5) {
                        Text(side.letter)
                            .font(.caption.weight(.bold).monospaced())
                            .frame(width: 16, height: 16)
                            .background(lit ? side.tint : Color.secondary.opacity(0.18), in: .circle)
                            .foregroundStyle(lit ? Color.white : Color.secondary)
                        Text(side.title).font(.callout.weight(lit ? .semibold : .regular))
                    }
                    .padding(.horizontal, 8)
                    .padding(.vertical, 3)
                    .background(lit ? side.tint.opacity(0.16) : .clear, in: .capsule)
                    .overlay(Capsule().strokeBorder(lit ? side.tint.opacity(0.6) : .clear, lineWidth: 1))
                    .contentShape(.capsule)
                }
                .buttonStyle(.plain)
                .foregroundStyle(lit ? side.tint : .secondary)
                .accessibilityLabel("Hear \(side.title)")
                .accessibilityAddTraits(lit ? .isSelected : [])
            }
        }
        .padding(2)
        .animation(.smooth(duration: 0.18), value: live)
        .disabled(!session.canCompare)
        .help(help)
        .accessibilityElement(children: .contain)
        .accessibilityLabel("A/B compare")
        .accessibilityValue("Hearing \(live.title)")
    }

    private var help: String {
        guard session.canCompare else { return "A/B compare is not available for AirPods output, which plays through Apple's own mixer." }
        var text = "⌘B switches between Processed (everything in the output chain) and Reference (plain stereo, every stage off)."
        if let m = session.measuredLoudness {
            text += String(format: " Level-matched: Processed %.1f LUFS, Reference %.1f LUFS, so the reference plays %+.1f dB.",
                           m.processed, m.reference, session.referenceGainDB)
        } else {
            text += " Levels are matched once both sides have been measured."
        }
        return text
    }
}

/// A compact, read-only picture of the output chain, each stage lit when it is on. Clicking a stage opens its inspector section.
struct SignalChainStrip: View {
    var project: SpatialProject
    var session: ProjectSession

    private var stages: [ChainStage] {
        let render = session.heard(project).render
        let stereoBeds = project.beds.filter { bed in project.clip(bed.clip).map { AmbisonicBed.isStereo(channels: $0.channels) } ?? false }.count
        return SignalChain.stages(for: render, sourceCount: project.audibleSources.count + project.bodies.count + project.beds.count,
                                  stereoBedCount: stereoBeds)
    }

    var body: some View {
        let live = session.listening
        HStack(spacing: 10) {
            LiveSideBadge(side: live, matching: session.isMatchingLevels, gainDB: session.referenceGainDB)
            ScrollView(.horizontal) {
                HStack(spacing: 2) {
                    ForEach(Array(stages.enumerated()), id: \.element.id) { index, stage in
                        if index > 0 {
                            Image(systemName: "chevron.compact.right")
                                .font(.caption2)
                                .foregroundStyle(.tertiary)
                                .accessibilityHidden(true)
                        }
                        StageChip(stage: stage, tint: live.tint) { session.revealInspector = stage.anchor }
                    }
                }
                .padding(.vertical, 2)
            }
            .scrollIndicators(.never)
        }
        .padding(.horizontal, 10)
        .padding(.vertical, 6)
        .glassPanel(cornerRadius: 16)
        .animation(.smooth(duration: 0.25), value: live)
        .accessibilityElement(children: .contain)
        .accessibilityLabel("Output chain")
    }
}

private struct StageChip: View {
    var stage: ChainStage
    var tint: Color
    var action: () -> Void
    @State private var hovering = false

    var body: some View {
        Button(action: action) {
            HStack(spacing: 4) {
                Image(systemName: stage.symbol).font(.caption).frame(width: 14)
                Text(stage.title).font(.caption.weight(stage.isOn ? .medium : .regular)).lineLimit(1)
            }
            .padding(.horizontal, 7)
            .padding(.vertical, 4)
            .foregroundStyle(stage.isOn ? AnyShapeStyle(tint) : AnyShapeStyle(.tertiary))
            .background(stage.isOn ? tint.opacity(hovering ? 0.22 : 0.13) : Color.secondary.opacity(hovering ? 0.12 : 0.05), in: .capsule)
            .overlay(Capsule().strokeBorder(stage.isOn ? tint.opacity(0.35) : Color.secondary.opacity(0.15), lineWidth: 0.5))
            .contentShape(.capsule)
        }
        .buttonStyle(.plain)
        .onHover { hovering = $0 }
        .help(stage.explanation + " Click to show its settings.")
        .accessibilityLabel(stage.title)
        .accessibilityValue(stage.isOn ? "On" : "Off")
        .accessibilityHint(stage.explanation)
    }
}

/// Which side is heard, in a word and a letter, with the level match beside the reference.
private struct LiveSideBadge: View {
    var side: ListeningSide
    var matching: Bool
    var gainDB: Double

    var body: some View {
        HStack(spacing: 6) {
            Image(systemName: side.symbol)
                .font(.callout.weight(.semibold))
                .contentTransition(.symbolEffect(.replace))
            VStack(alignment: .leading, spacing: 0) {
                Text("Hearing \(side.letter)").font(.caption2).foregroundStyle(.secondary)
                Text(side.title).font(.callout.weight(.semibold)).contentTransition(.interpolate)
            }
            if side == .reference {
                Text(matching ? "matching…" : String(format: "%+.1f dB", gainDB))
                    .font(.caption2.monospacedDigit())
                    .foregroundStyle(.secondary)
                    .help("The reference's gain to match the processed side's loudness")
            }
        }
        .foregroundStyle(side.tint)
        .padding(.horizontal, 9)
        .padding(.vertical, 4)
        .background(side.tint.opacity(0.14), in: .rect(cornerRadius: 10))
        .accessibilityElement(children: .combine)
    }
}

/// Shown once per user above the transport: how to hear what the processing does.
struct CompareHint: View {
    var onDismiss: () -> Void

    var body: some View {
        HStack(spacing: 10) {
            Image(systemName: "ear.and.waveform").font(.title3).foregroundStyle(Color.accentColor)
            VStack(alignment: .leading, spacing: 1) {
                Text("Hear what the processing does").font(.callout.weight(.semibold))
                Text("Press Play, then ⌘B to switch between Processed and a level-matched plain stereo Reference.")
                    .font(.caption).foregroundStyle(.secondary)
            }
            Spacer(minLength: 8)
            Button("Got It", action: onDismiss).buttonStyle(.glass).controlSize(.small)
        }
        .padding(.horizontal, 12)
        .padding(.vertical, 8)
        .glassPanel(cornerRadius: 16)
    }
}

/// An empty room: one clear way to start.
struct EmptySceneCard: View {
    var addSource: () -> Void
    var importAudio: () -> Void

    var body: some View {
        VStack(spacing: 10) {
            Image(systemName: "speaker.wave.2.circle")
                .font(.system(size: 36, weight: .light))
                .foregroundStyle(Palette.sourceTint)
                .symbolEffect(.pulse, options: .repeat(2))
            Text("Nothing is making sound").font(.headline)
            Text("Add a source to hear the room around you. It starts with a test signal; drop audio on it later.")
                .font(.callout).foregroundStyle(.secondary).multilineTextAlignment(.center)
                .frame(maxWidth: 300)
            HStack {
                Button("Add Source", systemImage: "speaker.plus", action: addSource)
                    .buttonStyle(.glassProminent)
                Button("Import Audio…", action: importAudio).buttonStyle(.glass)
            }
            .controlSize(.large)
        }
        .padding(20)
        .glassPanel(cornerRadius: 22)
    }
}

extension SpatialProject {
    /// A new source at the middle of the room playing noise bursts, so it is heard at once.
    mutating func addSource() -> UUID {
        let s = SoundSource(name: "Source \(sources.count + 1)", position: Vec3(plan: room.centroid, y: 1.5), content: .signal(.noiseBursts))
        sources.append(s)
        return s.id
    }

    mutating func addBody() -> UUID {
        let b = SoundingBody(name: "Body \(bodies.count + 1)", material: physicalMaterials.first?.id ?? "steel",
                             position: Vec3(plan: room.centroid, y: 1), size: Vec3(0.6, 0.4, 0.003))
        bodies.append(b)
        return b.id
    }
}
