import Charts
#if MARATHON_SPATIAL_LINKED
import CoreAudio
#endif
import StudioKit
import SwiftUI
import UniformTypeIdentifiers

struct InspectorView: View {
    /// What the inspector asks for when nothing else decides its height. It scrolls; a window sizes itself by this.
    static let idealHeight: CGFloat = 560

    @Binding var project: SpatialProject
    var session: ProjectSession

    var body: some View {
        ScrollViewReader { proxy in
            form
                .onChange(of: session.revealInspector, initial: true) { _, anchor in
                    guard let anchor else { return }
                    withAnimation(.smooth) { proxy.scrollTo(anchor, anchor: .top) }
                    session.revealInspector = nil
                }
        }
    }

    private var form: some View {
        Form {
            switch session.selection {
            case .listener?: ListenerInspector(listener: $project.listener, render: $project.render, session: session)
            case .bed(let id)?:
                if let i = project.beds.firstIndex(where: { $0.id == id }) {
                    BedInspector(bed: $project.beds[i], clip: project.clip(project.beds[i].clip))
                }
            case .source(let id)?:
                if let i = project.sources.firstIndex(where: { $0.id == id }) {
                    SourceInspector(source: $project.sources[i], project: project, session: session)
                }
            case .body(let id)?:
                if let i = project.bodies.firstIndex(where: { $0.id == id }) {
                    BodyInspector(item: $project.bodies[i], materials: project.physicalMaterials, session: session)
                }
            case .block(let id)?:
                if let i = project.room.blocks.firstIndex(where: { $0.id == id }) {
                    BlockInspector(block: $project.room.blocks[i], materials: project.materials)
                }
            case .wall(let i)?:
                if project.room.walls.indices.contains(i) {
                    Section("Wall \(i + 1)") { MaterialPicker(selection: $project.room.walls[i], materials: project.materials) }
                    RoomInspector(project: $project, session: session)
                }
            case .floor?:
                Section("Floor") { MaterialPicker(selection: $project.room.floor, materials: project.materials) }
                RoomInspector(project: $project, session: session)
            case .ceiling?:
                Section("Ceiling") { MaterialPicker(selection: $project.room.ceiling, materials: project.materials) }
                RoomInspector(project: $project, session: session)
            default:
                RoomInspector(project: $project, session: session)
            }
            RenderInspector(project: $project, session: session)
                .id(InspectorAnchor.render)
            OutputInspector(project: $project, session: session)
                .id(InspectorAnchor.output)
        }
        .formStyle(.grouped)
    }
}

struct MaterialPicker: View {
    @Binding var selection: MaterialID
    var materials: [AcousticMaterial]
    var label = "Material"

    var body: some View {
        Picker(label, selection: $selection) {
            ForEach(materials) { m in
                Label { Text(m.name) } icon: { MaterialSwatch(material: m) }.tag(m.id)
            }
        }
    }
}

private struct RoomInspector: View {
    @Binding var project: SpatialProject
    var session: ProjectSession
    @State private var userPresets: [RoomPreset] = []
    @State private var measured: MeasuredRoom?

    var body: some View {
        let estimate = RoomAcoustics.reverb(room: project.room, materials: project.materials)
        Section("Room") {
            Menu("Load Room Preset") {
                ForEach(RoomPreset.builtIn + userPresets) { preset in
                    Button(preset.name) { load(preset) }
                }
                Divider()
                Button("Save This Room as Preset") { savePreset() }
            }
            MetresField(label: "Ceiling height", value: $project.room.height)
            MaterialPicker(selection: $project.room.ceiling, materials: project.materials, label: "Ceiling")
            MaterialPicker(selection: $project.room.floor, materials: project.materials, label: "Floor")
            LabeledContent("Volume") { Text("\(project.room.volume, format: .number.precision(.fractionLength(1))) m³") }
            Button("Edit Materials…") { session.isEditingMaterials = true }
        }
        Section("Reverberation estimate") {
            Chart(Array(zip(estimate.bandsHz, estimate.eyringSeconds)), id: \.0) { band, seconds in
                BarMark(x: .value("Band", band < 1000 ? "\(band.formatted())" : "\(Int(band / 1000))k"), y: .value("RT60", seconds))
            }
            .chartYAxisLabel("seconds")
            .frame(height: 110)
            .accessibilityLabel("RT60 by octave band")
            LabeledContent("Mid RT60 (Eyring)") { Text("\(estimate.midSeconds, format: .number.precision(.fractionLength(2))) s") }
            if let measured {
                LabeledContent("Mid RT60 (library)") { Text("\(measured.midSeconds, format: .number.precision(.fractionLength(2))) s") }
                if let traced = measured.tracedMidSeconds {
                    LabeledContent("Mid RT60 (traced)") { Text("\(traced, format: .number.precision(.fractionLength(2))) s") }
                }
            }
            Text("Statistical estimate from volume and absorption. The traced figure comes from the energy field the convolution reverb is built from, and settles over a few seconds after the room changes.")
                .font(.caption)
                .foregroundStyle(.secondary)
        }
        .task(id: project.room) {
            // The traced field keeps converging after a change, so keep reading while the room is on screen.
            while !Task.isCancelled {
                measured = await session.engine.measuredRoom()
                try? await Task.sleep(for: .seconds(1))
            }
        }
        .task { await reload() }
    }

    private func reload() async { userPresets = await store.load().rooms }

    private var store: PresetStore {
        PresetStore(directory: FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0]
            .appendingPathComponent("Marathon Spatial Studio"))
    }

    private func load(_ preset: RoomPreset) {
        // Materials a preset names must exist: restore any the project lost.
        let used = Set(preset.room.walls + [preset.room.floor, preset.room.ceiling] + preset.room.blocks.map(\.material))
        for id in used where project.material(id) == nil {
            if let m = MaterialLibrary.acoustic.first(where: { $0.id == id }) { project.materials.append(m) }
        }
        project.room = preset.room
        session.selection = .room
    }

    private func savePreset() {
        let preset = RoomPreset(id: UUID().uuidString, name: "Room \(userPresets.count + 1)", room: project.room, isUser: true)
        Task {
            do {
                try await store.add(room: preset)
                await reload()
            } catch { session.alert = error.localizedDescription }
        }
    }
}

private struct BedInspector: View {
    @Binding var bed: AmbisonicBed
    var clip: ClipReference?

    var body: some View {
        let stereo = clip.map { AmbisonicBed.isStereo(channels: $0.channels) } ?? false
        Section(stereo ? "Stereo bed" : "Ambisonic bed") {
            TextField("Name", text: $bed.name)
            if let clip, let order = AmbisonicBed.order(channels: clip.channels) {
                LabeledContent("Order") { Text("\(order) (\(clip.channels) channels, ACN/SN3D)") }
            }
            if stereo {
                Text("Plays as plain stereo, fixed to the head, like a game's music. On headphones the stereo virtualizer (Output) can place it on two speakers in front of you.")
                    .font(.caption).foregroundStyle(.secondary)
            }
            LabeledContent("Gain") {
                Slider(value: $bed.gainDB, in: -60...12, step: 0.5) { Text("Gain") }
                    .labelsHidden()
                Text("\(bed.gainDB, format: .number.precision(.fractionLength(1))) dB").monospacedDigit().frame(width: 62, alignment: .trailing)
            }
            if !stereo {
                LabeledContent("Rotation") {
                    Slider(value: $bed.yawDegrees, in: -180...180, step: 1) { Text("Rotation") }
                        .labelsHidden()
                    Text("\(Int(bed.yawDegrees))°").monospacedDigit().frame(width: 44, alignment: .trailing)
                }
            }
            Toggle("Loop", isOn: $bed.loops)
            if !stereo { Toggle("Locked to the head", isOn: $bed.headLocked) }
        }
    }
}

private struct ListenerInspector: View {
    @Binding var listener: Listener
    @Binding var render: RenderSettings
    var session: ProjectSession

    var body: some View {
        @Bindable var session = session
        Section("Head tracking") {
            Toggle("Track headphones", isOn: $session.headTracking)
                .disabled(!session.headTracker.isAvailable || !session.outputIsHeadphones)
            Button("Recenter") { session.headTracker.recenter() }
                .disabled(!session.headTracking)
            if !session.headTracker.isAvailable {
                Text("No headphones with motion sensors are reported.").font(.caption).foregroundStyle(.secondary)
            }
            if session.outputIsHeadphones {
                Text(session.headTracker.isLive ? "Tracking live" : "Static listening · no current motion")
                    .font(.caption).foregroundStyle(.secondary)
                if session.headTracking {
                    Toggle("Smooth head motion", isOn: Binding(get: { session.headTracker.smoothing },
                                                               set: { session.headTracker.smoothing = $0 }))
                }
            }
            HeadTrackingLatencyRows(render: $render, session: session)
        }
        Section("Listener") {
            Vec3Fields(value: $listener.position)
            LabeledContent("Heading") {
                Slider(value: $listener.yawDegrees, in: -180...180, step: 1) { Text("Heading") }
                    .labelsHidden()
                Text("\(Int(listener.yawDegrees))°").monospacedDigit().frame(width: 44, alignment: .trailing)
            }
            LabeledContent("Pitch") {
                Slider(value: $listener.pitchDegrees, in: -90...90, step: 1) { Text("Pitch") }
                    .labelsHidden()
                Text("\(Int(listener.pitchDegrees))°").monospacedDigit().frame(width: 44, alignment: .trailing)
            }
        }
        MotionSection(motion: $listener.motion, home: listener.position)
    }
}

private struct SourceInspector: View {
    @Binding var source: SoundSource
    var project: SpatialProject
    var session: ProjectSession

    var body: some View {
        Section("Source") {
            TextField("Name", text: $source.name)
            Picker("Audio", selection: $source.content) {
                Text("None").tag(SourceContent.none)
                Section("Your audio") {
                    ForEach(project.clips) { Text($0.name).tag(SourceContent.clip($0.id)) }
                }
                Section("Test signals") {
                    ForEach(TestSignal.allCases) { Text($0.title).tag(SourceContent.signal($0)) }
                }
            }
            Button("Import Audio…") { session.isImporting = true }
            Toggle("Loop", isOn: $source.loops)
            MetresField(label: "Starts at", value: $source.startSeconds, unit: "s")
            LabeledContent("Gain") {
                Slider(value: $source.gainDB, in: -60...12, step: 0.5) { Text("Gain") }
                    .labelsHidden()
                Text("\(source.gainDB, format: .number.precision(.fractionLength(1))) dB").monospacedDigit().frame(width: 62, alignment: .trailing)
            }
            HStack {
                Toggle("Mute", isOn: $source.muted)
                Toggle("Solo", isOn: $source.solo)
            }
        }
        Section("Position") {
            Vec3Fields(value: $source.position)
            LabeledContent("Width") {
                HStack {
                    Slider(value: Binding(get: { source.width }, set: { source.width = $0 < 0.5 ? 0 : $0 }), in: 0...180, step: 1) { Text("Width") }
                        .labelsHidden()
                    Text(source.width < 0.5 ? "Point" : "\(Int(source.width))°").monospacedDigit().frame(width: 44, alignment: .trailing)
                }
            }
            .help("How much of the view the source fills from where you listen: an engine, a waterfall, a crowd. Wider is no louder, only less pinpoint.")
            if project.render.output == .stereo && source.width >= 0.5 {
                Text("Plain stereo has no width to spread into; it applies on headphones and 3D speakers.").font(.caption).foregroundStyle(.secondary)
            }
        }
        MotionSection(motion: $source.motion, home: source.position)
        Section("Directivity") {
            HStack(alignment: .center, spacing: 12) {
                PolarPlot(directivity: source.directivity).frame(width: 84, height: 84)
                VStack {
                    Slider(value: $source.directivity.dipoleWeight, in: 0...1) { Text("Omni to figure-8") }
                    Slider(value: $source.directivity.power, in: 0.5...8) { Text("Focus") }
                }
            }
            Slider(value: $source.directivity.yawDegrees, in: -180...180, step: 1) { Text("Aim") }
            Slider(value: $source.directivity.pitchDegrees, in: -90...90, step: 1) { Text("Tilt") }
        }
        Section("Propagation") {
            Toggle("Doppler", isOn: $source.doppler)
            Toggle("Air absorption", isOn: $source.airAbsorption)
            Toggle("Near field", isOn: $source.nearField)
            Toggle("Reflections", isOn: $source.reflections)
        }
    }
}

private struct PolarPlot: View {
    var directivity: Directivity

    var body: some View {
        Canvas { c, size in
            let m = CGPoint(x: size.width / 2, y: size.height / 2), r = min(size.width, size.height) / 2 - 2
            c.stroke(Path(ellipseIn: CGRect(x: m.x - r, y: m.y - r, width: 2 * r, height: 2 * r)), with: .color(.secondary.opacity(0.5)))
            var lobe = Path()
            for a in stride(from: 0.0, through: 360.0, by: 4.0) {
                let g = directivity.gain(offAxisDegrees: a) * r, t = a * .pi / 180
                let q = CGPoint(x: m.x + sin(t) * g, y: m.y - cos(t) * g)
                if a == 0 { lobe.move(to: q) } else { lobe.addLine(to: q) }
            }
            lobe.closeSubpath()
            c.fill(lobe, with: .color(Palette.sourceTint.opacity(0.5)))
            c.stroke(lobe, with: .color(Palette.sourceTint))
        }
        .accessibilityHidden(true)
    }
}

private struct MotionSection: View {
    @Binding var motion: Motion
    var home: Vec3

    private enum Kind: String, CaseIterable, Identifiable {
        case still, orbit, shuttle
        var id: String { rawValue }
    }

    private var kind: Binding<Kind> {
        Binding(get: {
            switch motion {
            case .still: .still
            case .orbit: .orbit
            case .shuttle: .shuttle
            }
        }, set: {
            switch $0 {
            case .still: motion = .still
            case .orbit: motion = .orbit(center: home.plan, radius: 2, periodSeconds: 8)
            case .shuttle: motion = .shuttle(offset: Vec3(4, 0, 0), periodSeconds: 6)
            }
        })
    }

    var body: some View {
        Section("Motion") {
            Picker("Path", selection: kind) {
                ForEach(Kind.allCases) { Text($0.rawValue.capitalized).tag($0) }
            }
            .pickerStyle(.segmented)
            switch motion {
            case .still: EmptyView()
            case let .orbit(center, radius, period):
                MetresField(label: "Radius", value: Binding(get: { radius }, set: { motion = .orbit(center: center, radius: $0, periodSeconds: period) }))
                MetresField(label: "Period", value: Binding(get: { period }, set: { motion = .orbit(center: center, radius: radius, periodSeconds: max(0.1, $0)) }), unit: "s")
            case let .shuttle(offset, period):
                Vec3Fields(labels: ["Travel X", "Travel Y", "Travel Z"], value: Binding(get: { offset }, set: { motion = .shuttle(offset: $0, periodSeconds: period) }))
                MetresField(label: "Period", value: Binding(get: { period }, set: { motion = .shuttle(offset: offset, periodSeconds: max(0.1, $0)) }), unit: "s")
            }
        }
    }
}

private struct BodyInspector: View {
    @Binding var item: SoundingBody
    var materials: [PhysicalMaterial]
    var session: ProjectSession

    var body: some View {
        Section("Body") {
            TextField("Name", text: $item.name)
            Picker("Material", selection: $item.material) {
                ForEach(materials) { Text($0.name).tag($0.id) }
            }
            Vec3Fields(labels: ["Length", "Width", "Thickness"], value: $item.size)
            MetresField(label: "Wall", value: $item.wallThicknessM)
            LabeledContent("Modelled as") { Text(item.modelName) }
            LabeledContent("Mass") {
                let density = materials.first { $0.id == item.material }?.densityKgM3 ?? 0
                Text("\(item.massKg(density: density), format: .number.precision(.significantDigits(3))) kg")
            }
            LabeledContent("Gain") {
                Slider(value: $item.gainDB, in: -60...12, step: 0.5) { Text("Gain") }
                    .labelsHidden()
                Text("\(item.gainDB, format: .number.precision(.fractionLength(1))) dB").monospacedDigit().frame(width: 62, alignment: .trailing)
            }
            Button("Strike") {
                session.engine.strike(Strike(body: item.id, timeSeconds: session.playhead, u: 0.37, v: 0.41,
                                             impulseNs: session.strikeImpulseNs, contactSeconds: session.strikeContactSeconds))
            }
            .disabled(!session.engine.status.canStrike)
        }
        Section("Position") { Vec3Fields(value: $item.position) }
    }
}

private struct BlockInspector: View {
    @Binding var block: Block
    var materials: [AcousticMaterial]

    var body: some View {
        Section("Block") {
            TextField("Name", text: $block.name)
            MaterialPicker(selection: $block.material, materials: materials)
        }
        Section("Centre") { Vec3Fields(value: $block.center) }
        Section("Size") { Vec3Fields(labels: ["Width", "Height", "Depth"], value: $block.size) }
    }
}

private struct RenderInspector: View {
    @Binding var project: SpatialProject
    var session: ProjectSession
    @State private var userPresets: [RenderPreset] = []

    private var store: PresetStore {
        PresetStore(directory: FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0]
            .appendingPathComponent("Marathon Spatial Studio"))
    }

    var body: some View {
        Section("Render") {
            Menu("Load Render Preset") {
                ForEach(RenderPreset.builtIn + userPresets) { preset in
                    Button(preset.name) {
                        var next = preset.settings
                        next.hrtfSet = project.render.hrtfSet
                        next.hrtfFit = project.render.hrtfFit
                        project.render = next
                    }
                }
                Divider()
                Button("Save These Settings as Preset") { save() }
            }
            OutputChooser(selection: $project.render.output)
            LabeledContent("HRTF set") {
                Button {
                    session.isBrowsingHRTF = true
                } label: {
                    HStack(spacing: Theme.Space.half) {
                        Text(hrtfName).lineLimit(1).truncationMode(.middle)
                        Image(systemName: "chevron.up.chevron.down").font(.caption).foregroundStyle(.secondary)
                    }
                }
                .buttonStyle(.borderless)
                .help("Browse every set, with its measurement and licence")
                .accessibilityLabel("HRTF set, \(hrtfName)")
                .accessibilityHint("Opens the HRTF library")
            }
            .disabled(!project.render.output.isBinaural)
            .fileImporter(isPresented: Binding(get: { session.isImportingHRTF }, set: { session.isImportingHRTF = $0 }),
                          allowedContentTypes: [UTType(filenameExtension: "sofa") ?? .data]) { result in
                importHRTF(result)
            }
            if project.render.output == .speakers3D {
                LabeledContent("Speaker angle") {
                    HStack {
                        Slider(value: $project.render.crosstalkSettings.spanDegrees, in: 2...60, step: 1)
                        Text("\(Int(project.render.crosstalkSettings.spanDegrees))°").monospacedDigit().frame(width: 36, alignment: .trailing)
                    }
                }
                LabeledContent("Speaker distance") {
                    HStack {
                        Slider(value: $project.render.crosstalkSettings.distanceMetres, in: 0.3...2, step: 0.05)
                        Text(String(format: "%.2f m", project.render.crosstalkSettings.distanceMetres)).monospacedDigit().frame(width: 52, alignment: .trailing)
                    }
                }
                LabeledContent("Where I sit") {
                    HStack {
                        Slider(value: Binding(get: { project.render.crosstalkSettings.seatOffsetMetres ?? 0 },
                                              set: { project.render.crosstalkSettings.seatOffsetMetres = $0 }), in: -0.4...0.4, step: 0.01)
                        Text(seatText(project.render.crosstalkSettings.seatOffsetMetres ?? 0)).monospacedDigit().frame(width: 64, alignment: .trailing)
                    }
                }
                .disabled(project.render.crosstalkSettings.headTracking)
                .help("How far you sit to the left or right of the point between the speakers. The camera, when on, replaces this.")
                SeatMeasureButton(project: $project, session: session)
                Toggle("Follow where I sit with the camera", isOn: $project.render.crosstalkSettings.headTracking)
                    .disabled(!session.cameraTracker.isAvailable)
                Text(session.cameraTracker.isRefused
                     ? "Camera access is off for Marathon Spatial Studio. Turn it on in System Settings, Privacy & Security, Camera."
                     : "Sit centred in front of the speakers. Each speaker's angle off centre: a laptop about 10°, monitor speakers 15°, desk speakers 30°. "
                       + "With the camera on, the effect follows you as you shift or lean in and back; no image is kept.")
                    .font(.caption).foregroundStyle(.secondary)
            }
            if project.render.output == .stereo || project.render.output == .speakers3D {
                LabeledContent("Virtual bass") {
                    HStack {
                        Slider(value: Binding(get: { project.render.virtualBass ?? 0 }, set: { project.render.virtualBass = $0 }), in: 0...2, step: 0.1)
                        Text((project.render.virtualBass ?? 0) == 0 ? "Off" : String(format: "%.1f", project.render.virtualBass ?? 0))
                            .monospacedDigit().frame(width: 36, alignment: .trailing)
                    }
                }
                Picker("Speakers", selection: Binding(get: { project.render.virtualBassCutoffHz ?? 160 }, set: { project.render.virtualBassCutoffHz = $0 })) {
                    Text("Laptop").tag(160.0)
                    Text("Small desk pair").tag(90.0)
                }
                .disabled((project.render.virtualBass ?? 0) == 0)
                Text("Small speakers cannot play deep bass. Virtual bass adds its harmonics, which your ear hears as the missing low note.")
                    .font(.caption).foregroundStyle(.secondary)
            }
            if let id = project.render.hrtfSet, let set = session.hrtfSets.first(where: { $0.id == id }) {
                Text("\(set.detail). Licence: \(set.licence).").font(.caption).foregroundStyle(.secondary)
                if let fit = project.render.hrtfFit, fit.winner == id {
                    Text(fit.summary).font(.caption).foregroundStyle(.secondary)
                }
            }
            Button("Find My HRTF…", systemImage: "ear") { session.isFittingHRTF = true }
                .disabled(!project.render.output.isBinaural || session.hrtfSets.count < 2)
                .help("A two-minute listening tournament: which head lets you tell front from behind and up from down best")
            LabeledContent("Head width") {
                HStack {
                    Slider(value: Binding(get: { project.render.headWidthMetres ?? 0.152 },
                                          set: { project.render.headWidthMetres = abs($0 - 0.152) < 0.0015 ? nil : $0 }), in: 0.12...0.18, step: 0.002)
                    Text(project.render.headWidthMetres.map { "\(Int(($0 * 100).rounded())) cm" } ?? "Average")
                        .monospacedDigit().frame(width: 64, alignment: .trailing)
                }
            }
            .disabled(!project.render.output.isBinaural)
            .help("Ear to ear, just above the ears. A wider head hears sounds to the side arrive further apart at the two ears.")
            if project.render.output == .binaural {
                HeadphoneEQRow(eq: $project.render.headphoneEQ)
            }
            if project.render.output == .binaural || project.render.output == .appleSpatial {
                Toggle("Room floor", isOn: Binding(get: { project.render.roomFloorDB != nil }, set: { project.render.roomFloorDB = $0 ? -20 : nil }))
                    .help("A quiet living-room tail under everything, which brings dry sounds out of your head")
                if project.render.output == .binaural, project.render.roomFloorDB != nil {
                    YourRoomRow(render: $project.render, headTracked: session.headTracker.isLive)
                }
                if let db = project.render.roomFloorDB, project.render.matchedRoom == nil {
                    LabeledContent("Room floor level") {
                        HStack {
                            Slider(value: Binding(get: { db }, set: { project.render.roomFloorDB = $0 }), in: -36...(-6), step: 1)
                            Text("\(Int(db)) dB").monospacedDigit().frame(width: 48, alignment: .trailing)
                        }
                    }
                }
            }
            if project.render.output == .binaural {
                Text("Turn off your headphones' own spatial audio mode: this is already binaural.")
                    .font(.caption)
                    .foregroundStyle(.secondary)
            }
            Toggle("Early reflections", isOn: $project.render.earlyReflections)
            Stepper("Drawn reflection order \(project.render.reflectionOrder)", value: $project.render.reflectionOrder, in: 1...3)
                .disabled(!project.render.earlyReflections)
            Group {
                Toggle("Late reverb", isOn: $project.render.lateReverb)
                HStack {
                    Text("Reverb trim").fixedSize()
                    Slider(value: $project.render.reverbTrimDB, in: -24...12, step: 0.5) { Text("Reverb trim") }
                        .labelsHidden()
                    Text("\(project.render.reverbTrimDB, format: .number.precision(.fractionLength(1))) dB").monospacedDigit().frame(width: 62, alignment: .trailing)
                }
            }
            .disabled(!session.engine.status.hasLateReverb)
            if !session.engine.status.hasLateReverb {
                Text("The library is not linked, so nothing here renders late reverb.")
                    .font(.caption)
                    .foregroundStyle(.secondary)
            }
            Toggle("Peak limiter", isOn: $project.render.limiter)
            // The label keeps its width (it wrapped to "Mas-ter" in a narrow inspector).
            HStack {
                Text("Master").fixedSize()
                Slider(value: $project.render.masterGainDB, in: -60...12, step: 0.5) { Text("Master") }
                    .labelsHidden()
                Text("\(project.render.masterGainDB, format: .number.precision(.fractionLength(1))) dB").monospacedDigit().frame(width: 62, alignment: .trailing)
            }
            MetresField(label: "Timeline length", value: $project.timelineSeconds, unit: "s")
            AdvancedRenderRows(advanced: $project.render.advancedSettings, output: project.render.output, isPlaying: session.isPlaying)
        }
        .task { userPresets = await store.load().renders }
    }

    private var hrtfName: String {
        guard let id = project.render.hrtfSet else { return "Library default" }
        return session.hrtfSets.first { $0.id == id }?.name ?? id
    }

    private func importHRTF(_ result: Result<URL, Error>) {
        Task {
            do {
                let set = try await session.engine.importHRTF(result.get())
                session.hrtfSets = await session.engine.hrtfSets()
                project.render.hrtfSet = set.id
            } catch { session.alert = error.localizedDescription }
        }
    }

    private func save() {
        let preset = RenderPreset(id: UUID().uuidString, name: "Render \(userPresets.count + 1)", settings: project.render, isUser: true)
        Task {
            do {
                try await store.add(render: preset)
                userPresets = await store.load().renders
            } catch { session.alert = error.localizedDescription }
        }
    }
}

/// The project's acoustic materials, editable band by band so measured data can go in.
struct MaterialEditor: View {
    @Binding var project: SpatialProject
    @State private var selected: MaterialID?
    @Environment(\.dismiss) private var dismiss

    var body: some View {
        NavigationSplitView {
            List(project.materials, selection: $selected) { m in
                Label { Text(m.name) } icon: { MaterialSwatch(material: m) }.tag(m.id)
            }
            .safeAreaInset(edge: .bottom) {
                Button("New Material", systemImage: "plus") { add() }.padding(8)
            }
            .navigationSplitViewColumnWidth(220)
        } detail: {
            if let i = project.materials.firstIndex(where: { $0.id == selected }) {
                Form {
                    TextField("Name", text: $project.materials[i].name)
                    Section("Absorption coefficient") {
                        ForEach(AcousticMaterial.bandsHz.indices, id: \.self) { b in
                            let hz = AcousticMaterial.bandsHz[b]
                            LabeledContent(hz < 1000 ? "\(hz.formatted()) Hz" : "\(Int(hz / 1000)) kHz") {
                                Slider(value: $project.materials[i].absorption[b], in: 0...1) { Text("\(Int(hz)) hertz") }
                                    .labelsHidden()
                                TextField("Value", value: $project.materials[i].absorption[b], format: .number.precision(.fractionLength(2)))
                                    .labelsHidden()
                                    .frame(width: 54)
                            }
                        }
                    }
                    Section("Surface") {
                        LabeledContent("Scattering") {
                            Slider(value: $project.materials[i].scattering, in: 0...1) { Text("Scattering") }
                                .labelsHidden()
                            Text("\(project.materials[i].scattering, format: .number.precision(.fractionLength(2)))").monospacedDigit()
                        }
                        MetresField(label: "Transmission", value: $project.materials[i].transmissionDB, unit: "dB")
                    }
                }
                .formStyle(.grouped)
            } else {
                ContentUnavailableView("Select a Material", systemImage: "square.3.layers.3d")
            }
        }
        .frame(minWidth: 680, minHeight: 500)
        .toolbar {
            ToolbarItem(placement: .confirmationAction) { Button("Done") { dismiss() } }
        }
    }

    private func add() {
        let id = UUID().uuidString
        project.materials.append(AcousticMaterial(id: id, name: "Custom \(project.materials.count + 1)", absorption: Array(repeating: 0.1, count: AcousticMaterial.bandsHz.count),
                                                  scattering: 0.1, transmissionDB: -30, swatch: project.materials.count))
        selected = id
    }
}

/// A seat offset as people say it: centred, or so many centimetres left or right.
func seatText(_ metres: Double) -> String {
    let cm = Int((abs(metres) * 100).rounded())
    return cm == 0 ? "Centre" : "\(cm) cm \(metres < 0 ? "left" : "right")"
}

/// Measures where the listener sits with the camera, once, and keeps it as the manual seat; the camera is off again afterwards.
private struct SeatMeasureButton: View {
    @Binding var project: SpatialProject
    var session: ProjectSession
    @State private var measuring = false
    @State private var note: String?

    var body: some View {
        VStack(alignment: .leading, spacing: 4) {
            Button(measuring ? "Measuring, hold still" : "Measure Where I Sit", systemImage: "camera.viewfinder") {
                measuring = true
                note = nil
                session.holdSounds(.headTrackerCalibration, true)
                Task {
                    defer { session.holdSounds(.headTrackerCalibration, false) }
                    if let seat = await session.cameraTracker.measureSeat() {
                        project.render.crosstalkSettings.seatOffsetMetres = min(0.4, max(-0.4, seat.xMetres))
                        note = "Measured: \(seatText(seat.xMetres)). The camera is off again."
                    } else {
                        note = session.cameraTracker.isRefused ? "Camera access is off for this app." : "No one was in view. Sit in front of the camera and try again."
                    }
                    measuring = false
                }
            }
            .disabled(measuring || project.render.crosstalkSettings.headTracking || !session.cameraTracker.isAvailable)
            .help("Looks for two seconds, keeps where you sit, then turns the camera off. Nothing watches you afterwards.")
            if let note { Text(note).font(.caption).foregroundStyle(.secondary) }
        }
    }
}

/// The three ways to listen, as tiles: what you have on your desk or your head, not an engineering term.
private struct OutputChooser: View {
    @Binding var selection: OutputMode

    private func symbol(_ m: OutputMode) -> String {
        switch m {
        case .binaural: "headphones"
        case .stereo: "hifispeaker.2"
        case .speakers3D: "hifispeaker.2.fill"
        case .appleSpatial: "airpods.pro"
        }
    }
    private func name(_ m: OutputMode) -> String {
        switch m {
        case .binaural: "Headphones"
        case .stereo: "Speakers"
        case .speakers3D: "3D Speakers"
        case .appleSpatial: "AirPods"
        }
    }
    private func explanation(_ m: OutputMode) -> String {
        switch m {
        case .binaural: "Full 3D sound, above and behind you, through any headphones."
        case .stereo: "Plain left and right panning on two speakers. Works anywhere in the room."
        case .speakers3D: "3D sound on two speakers for one listener sitting in front of them, as at a desk or a laptop."
        case .appleSpatial: "Apple renders the 3D sound with your AirPods' head tracking and, if you set one up, your personal Spatial Audio profile."
        }
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            Text("Listen on").font(.subheadline).foregroundStyle(.secondary)
            HStack(spacing: 8) {
                ForEach(OutputMode.allCases) { mode in
                    Button { selection = mode } label: {
                        VStack(spacing: 6) {
                            Image(systemName: symbol(mode)).font(.title2).frame(height: 26)
                            Text(name(mode)).font(.caption.weight(.medium)).lineLimit(1).minimumScaleFactor(0.8)
                        }
                        .frame(maxWidth: .infinity, minHeight: 64)
                        .contentShape(.rect(cornerRadius: 10))
                    }
                    .buttonStyle(.plain)
                    .foregroundStyle(selection == mode ? Color.accentColor : .primary)
                    .background(selection == mode ? Color.accentColor.opacity(0.14) : Color.secondary.opacity(0.08), in: .rect(cornerRadius: 10))
                    .overlay(RoundedRectangle(cornerRadius: 10).strokeBorder(selection == mode ? Color.accentColor : .clear, lineWidth: 1.5))
                    .accessibilityLabel(name(mode))
                    .accessibilityAddTraits(selection == mode ? .isSelected : [])
                    .help(explanation(mode))
                }
            }
            Text(explanation(selection)).font(.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
        }
        .padding(.vertical, 2)
    }
}

/// The listener's headphone correction: import an Equalizer APO / AutoEq file, see what it holds, turn it on or off.
private struct HeadphoneEQRow: View {
    @Binding var eq: HeadphoneEQ?
    @State private var importing = false
    @State private var note: String?
    @State private var profiles = HeadphoneProfileLibrary()
    @State private var rawDeviceName: String?
    @State private var confirmingDevice = false
    private let profileStorageKey = "headphoneProfiles.local.v1"

    var body: some View {
        VStack(alignment: .leading, spacing: 4) {
            LabeledContent("Headphone EQ") {
                HStack(spacing: 8) {
                    if let current = eq {
                        Toggle(current.name, isOn: Binding(get: { current.enabled }, set: { eq?.enabled = $0 }))
                            .toggleStyle(.switch)
                            .lineLimit(1)
                        Button("Remove", systemImage: "xmark.circle.fill") { eq = nil }
                            .labelStyle(.iconOnly)
                            .buttonStyle(.borderless)
                            .help("Remove this correction")
                    } else {
                        Button("Import…") { importing = true }
                    }
                }
            }
            HStack {
                Button("Refresh output name") { refreshDevice() }
                Text(rawDeviceName ?? "Output name unavailable").font(.caption).lineLimit(2)
            }
            if let name = rawDeviceName {
                ForEach(profiles.suggestions(forRawDeviceName: name)) { profile in
                    Button("Apply confirmed profile: \(profile.correction.name)") {
                        guard currentRawHeadphoneDeviceName() == name else {
                            refreshDevice(); note = "Output changed. Review the current device before applying."; return
                        }
                        applyProfile(profile)
                    }
                }
            }
            if !profiles.profiles.isEmpty {
                Menu("Choose a saved profile manually…") {
                    ForEach(profiles.profiles) { profile in
                        Button(profile.correction.name) { applyProfile(profile) }
                    }
                }
                Menu("Forget a saved profile…") {
                    ForEach(profiles.profiles) { profile in
                        Button(profile.correction.name) { profiles.forget(profileID: profile.id); saveProfiles() }
                    }
                }
            }
            if eq != nil {
                HStack {
                    Button("Save current profile locally") {
                        if let eq { profiles.remember(eq); saveProfiles(); note = "Saved locally; no device match is assumed." }
                    }
                    Button("Confirm for this device…") { refreshDevice(); confirmingDevice = true }
                        .disabled(rawDeviceName == nil)
                }
            }
            Text(note ?? (eq == nil
                ? "Correct your headphones' own tone so the 3D cues land where they should. Use a ParametricEQ.txt for your model (Equalizer APO or AutoEq)."
                : "\(eq.map { HapticRenderBridge.filterCount($0.text) } ?? 0) filters applied to headphone output."))
                .font(.caption)
                .foregroundStyle(.secondary)
        }
        .onAppear {
            if let data = UserDefaults.standard.data(forKey: profileStorageKey),
               let saved = try? JSONDecoder().decode(HeadphoneProfileLibrary.self, from: data) { profiles = saved }
            refreshDevice()
        }
        .confirmationDialog("Confirm that this is your headphone model and this EQ is intended for it: \(rawDeviceName ?? "unavailable")", isPresented: $confirmingDevice, titleVisibility: .visible) {
            Button("Confirm exact device association") {
                guard let name = rawDeviceName, currentRawHeadphoneDeviceName() == name, let eq else {
                    refreshDevice(); note = "Output changed or is unavailable. Confirm again."; return
                }
                let id = profiles.remember(eq)
                profiles.confirm(profileID: id, rawDeviceName: name)
                saveProfiles()
                note = "Exact name confirmed locally. Future suggestions still require Apply."
            }
            Button("Cancel", role: .cancel) {}
        }
        .fileImporter(isPresented: $importing, allowedContentTypes: [.plainText, .text]) { result in
            guard case .success(let url) = result else { return }
            let scoped = url.startAccessingSecurityScopedResource()
            defer { if scoped { url.stopAccessingSecurityScopedResource() } }
            guard let text = try? String(contentsOf: url, encoding: .utf8), HapticRenderBridge.filterCount(text) > 0 else {
                note = "That file holds no parametric filters."
                return
            }
            note = nil
            let imported = HeadphoneEQ(name: url.deletingPathExtension().lastPathComponent, text: text)
            eq = imported
            profiles.remember(imported)
            saveProfiles()
        }
    }
    private func refreshDevice() { rawDeviceName = currentRawHeadphoneDeviceName() }
    private func saveProfiles() {
        do { UserDefaults.standard.set(try JSONEncoder().encode(profiles), forKey: profileStorageKey) }
        catch { note = "Could not save profiles: \(error.localizedDescription)" }
    }
    private func applyProfile(_ profile: HeadphoneProfile) {
        guard HapticRenderBridge.filterCount(profile.correction.text) > 0 else { note = "Saved profile has no valid parametric filters."; return }
        var correction = profile.correction; correction.enabled = true
        eq = correction
        note = "Applied \(correction.name). Verify the exact model, connection and device EQ settings."
    }
}

/// Device access belongs to the linked UI layer. Pure StudioKit tests supply names as data.
private func currentRawHeadphoneDeviceName() -> String? {
    #if MARATHON_SPATIAL_LINKED
    var device = AudioDeviceID(0)
    var size = UInt32(MemoryLayout<AudioDeviceID>.size)
    var address = AudioObjectPropertyAddress(mSelector: kAudioHardwarePropertyDefaultOutputDevice, mScope: kAudioObjectPropertyScopeGlobal, mElement: kAudioObjectPropertyElementMain)
    guard AudioObjectGetPropertyData(AudioObjectID(kAudioObjectSystemObject), &address, 0, nil, &size, &device) == noErr, device != 0 else { return nil }
    address.mSelector = kAudioObjectPropertyName
    var name: Unmanaged<CFString>?
    size = UInt32(MemoryLayout.size(ofValue: name))
    guard AudioObjectGetPropertyData(device, &address, 0, nil, &size, &name) == noErr, let name else { return nil }
    let value = name.takeRetainedValue() as String
    return value.isEmpty ? nil : value
    #else
    return nil
    #endif
}

/// Engine choices most projects never touch, folded away: the ambisonic decoder and order. Either rebuilds the engine.
struct AdvancedRenderRows: View {
    @Binding var advanced: AdvancedRenderSettings
    var output: OutputMode
    var isPlaying: Bool
    @State private var expanded = false

    var body: some View {
        DisclosureGroup("Advanced", isExpanded: $expanded) {
            Picker("Decoder", selection: $advanced.decoder) {
                ForEach(BinauralDecoderChoice.allCases) { Text($0.title).tag($0) }
            }
            .help("How beds, reflections spread into the mix and reverb tails reach the ears. Direct sources are unaffected.")
            Text(advanced.decoder.summary).font(.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
            Stepper(value: $advanced.ambisonicOrder, in: 1...7) {
                LabeledContent("Ambisonic order", value: "\(advanced.ambisonicOrder)")
            }
            .help("The shared mix's order: higher keeps beds and reverb sharper and costs more. 3 is the default.")
            Text(caption).font(.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
            if !advanced.isDefault {
                Button("Restore Defaults") { advanced = AdvancedRenderSettings() }
                    .buttonStyle(.borderless)
            }
        }
        .accessibilityHint("Decoder and ambisonic order")
    }

    private var caption: String {
        var text = output.isBinaural ? "The decoder acts on headphone and 3D speaker output."
            : "The decoder acts on headphone and 3D speaker output only; this output does not use it."
        text += " Changing either rebuilds the engine"
        text += isPlaying ? ", which stops playback." : "."
        return text
    }
}
