import StudioKit
import SwiftUI
import UniformTypeIdentifiers

extension UTType {
    /// Declared in Support/Info.plist; the bundle script puts it in the app.
    static let spatialProject = UTType(exportedAs: "org.marathonspatial.project", conformingTo: .package)
}

struct ProjectDocument: FileDocument {
    static var readableContentTypes: [UTType] { [.spatialProject] }

    var project: SpatialProject

    init(project: SpatialProject = .starter()) { self.project = project }

    init(configuration: ReadConfiguration) throws {
        project = try ProjectPackage.read(configuration.file, store: .shared)
    }

    func fileWrapper(configuration: WriteConfiguration) throws -> FileWrapper {
        let wrapper = try ProjectPackage.write(project, store: .shared)
        Task { @MainActor in SaveCues.shared.documentWritten() }
        return wrapper
    }
}

@main
struct MarathonSpatialStudioApp: App {
    var body: some Scene {
        DocumentGroup(newDocument: ProjectDocument()) { file in
            ProjectWindow(document: file.$document, isNewDocument: file.fileURL == nil)
                .onAppear { SaveCues.shared.start() }
        }
        .defaultSize(width: 1280, height: 820)
        // Never larger than the screen it opens on: a 1440x900 display has about 1440x875 below the menu bar.
        .defaultWindowPlacement { _, context in
            let visible = context.defaultDisplay.visibleRect
            return WindowPlacement(size: CGSize(width: min(1280, visible.width - 40), height: min(820, visible.height - 40)))
        }
        .commands { StudioCommands() }

        Window("Listening checks", id: "listening-checks") { ListeningCheckView() }

        Settings { PreferencesView() }
    }
}

struct PreferencesView: View {
    var body: some View {
        TabView {
            Tab("General", systemImage: "gearshape") { GeneralSettings() }
            Tab("Sounds", systemImage: "speaker.wave.2") { SoundSettings() }
        }
        .frame(width: 460)
        .tint(Theme.accent)
    }
}

private struct GeneralSettings: View {
    @AppStorage("reflectionPathLimit") private var pathLimit = 64
    @AppStorage("meterRefreshHz") private var meterHz = 30.0

    var body: some View {
        Form {
            Section("Room plan") {
                Stepper(value: $pathLimit, in: 8...256, step: 8) {
                    LabeledContent("Reflection paths drawn", value: pathLimit.formatted())
                }
                .help("How many mirror-image paths the plan draws. They are a picture; the render traces its own.")
            }
            Section("Meters") {
                Picker("Refresh", selection: $meterHz) {
                    Text("15 per second").tag(15.0)
                    Text("30 per second").tag(30.0)
                    Text("60 per second").tag(60.0)
                }
            }
        }
        .formStyle(.grouped)
        .scrollDisabled(true)
        .fixedSize(horizontal: false, vertical: true)
    }
}

private struct SoundSettings: View {
    var body: some View {
        Form { SoundSettingsSection() }
            .formStyle(.grouped)
            .scrollDisabled(true)
            .fixedSize(horizontal: false, vertical: true)
    }
}

struct StudioCommands: Commands {
    @Environment(\.openWindow) private var openWindow
    @FocusedValue(\.projectSession) private var session

    var body: some Commands {
        CommandGroup(after: .appSettings) {
            Button("Listening Checks…") { openWindow(id: "listening-checks") }
            Button("Set Up Listening…") { session?.isSettingUpListening = true }
                .keyboardShortcut("l", modifiers: [.command, .option])
                .disabled(session == nil)
        }
        CommandMenu("Transport") {
            Button(session?.isPlaying == true ? "Stop" : "Play") { session?.togglePlayback() }
                .keyboardShortcut("r", modifiers: .command)
                .disabled(session?.engine.status.canPlay != true)
            Button("Return to Start") { session?.seek(to: 0) }
                .keyboardShortcut(.leftArrow, modifiers: [.command, .option])
                .disabled(session == nil)
            Toggle("Record Strikes", isOn: Binding(get: { session?.isRecordingStrikes ?? false },
                                                   set: { session?.isRecordingStrikes = $0 }))
                .keyboardShortcut("r", modifiers: [.command, .shift])
                .disabled(session == nil)
            Divider()
            Button(session?.listeningTarget == .reference ? "Hear Processed (A)" : "Hear Reference (B)") { session?.toggleCompare() }
                .keyboardShortcut("b", modifiers: .command)
                .disabled(session?.canCompare != true)
            Divider()
            Button("Export Audio…") { session?.isExporting = true }
                .keyboardShortcut("e", modifiers: .command)
                .disabled(session == nil)
        }
        CommandMenu("Scene") {
            Button("Import Audio…") { session?.isImporting = true }
                .keyboardShortcut("i", modifiers: [.command, .shift])
                .disabled(session == nil)
            Button("Edit Materials…") { session?.isEditingMaterials = true }
            Button("Find My HRTF…") { session?.isFittingHRTF = true }
                .keyboardShortcut("m", modifiers: [.command, .shift])
                .disabled(session == nil)
            Button("Calibrate Speakers…") { session?.isCalibratingSpeakers = true }
                .disabled(session == nil || !SpeakerCalibrationAvailability.isAvailable)
            Divider()
            ForEach(Array(EditTool.allCases.enumerated()), id: \.element) { index, tool in
                Button(tool.title) { session?.tool = tool }
                    .keyboardShortcut(KeyEquivalent(Character("\(index + 1)")), modifiers: .command)
                    .disabled(session == nil)
            }
            Divider()
            Button("Select Next Object") { session?.cycleSelection() }
                .keyboardShortcut("]", modifiers: .command)
                .disabled(session == nil)
            Button("Delete Selection") { session?.requestDelete = true }
                .keyboardShortcut(.delete, modifiers: .command)
                .disabled(session == nil)
        }
        CommandGroup(after: .toolbar) {
            Button("Room") { session?.workspace = .room }.keyboardShortcut("1", modifiers: [.command, .option])
            Button("Playground") { session?.workspace = .playground }.keyboardShortcut("2", modifiers: [.command, .option])
            Button("Haptics") { session?.workspace = .haptics }.keyboardShortcut("3", modifiers: [.command, .option])
            Toggle("Reflection Paths", isOn: Binding(get: { session?.showReflections ?? true },
                                                     set: { session?.showReflections = $0 }))
                .keyboardShortcut("p", modifiers: [.command, .shift])
            Button("Zoom In") { session?.zoom *= 1.25 }.keyboardShortcut("=", modifiers: .command)
            Button("Zoom Out") { session?.zoom /= 1.25 }.keyboardShortcut("-", modifiers: .command)
            Button("Fit Room") { session?.zoom = 1 }.keyboardShortcut("0", modifiers: .command)
        }
    }
}

extension FocusedValues {
    @Entry var projectSession: ProjectSession?
}
