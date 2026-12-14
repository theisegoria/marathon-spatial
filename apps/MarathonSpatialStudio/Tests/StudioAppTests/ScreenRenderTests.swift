import AppKit
import StudioKit
import SwiftUI
import Testing
@testable import MarathonSpatialStudio

// Key screens drawn offscreen to PNG (an NSHostingView into a bitmap with cacheDisplay(in:to:)), in light and dark, so the layout
// can be looked at without opening a window. Liquid Glass draws as a flat fallback here. Only with STUDIO_RENDER_SCREENS set:
// the PNGs go to that folder (the worktree's build/screens, which git ignores).

private let screensDirectory: URL? = ProcessInfo.processInfo.environment["STUDIO_RENDER_SCREENS"].map { URL(fileURLWithPath: $0, isDirectory: true) }

@MainActor
private func snapshot<V: View>(_ view: V, size: CGSize, name: String) throws {
    guard let dir = screensDirectory else { return }
    try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
    for dark in [false, true] {
        let root = view
            .frame(width: size.width, height: size.height)
            .background(Color(nsColor: .windowBackgroundColor))
            .environment(\.colorScheme, dark ? .dark : .light)
            .tint(Theme.accent)
        let host = NSHostingView(rootView: root)
        let appearance = NSAppearance(named: dark ? .darkAqua : .aqua)!
        host.appearance = appearance
        host.frame = CGRect(origin: .zero, size: size)
        host.layoutSubtreeIfNeeded()
        RunLoop.main.run(until: Date().addingTimeInterval(0.1))
        host.layoutSubtreeIfNeeded()
        guard let rep = host.bitmapImageRepForCachingDisplay(in: host.bounds) else { throw CocoaError(.fileWriteUnknown) }
        appearance.performAsCurrentDrawingAppearance { host.cacheDisplay(in: host.bounds, to: rep) }
        guard let png = rep.representation(using: .png, properties: [:]) else { throw CocoaError(.fileWriteUnknown) }
        try png.write(to: dir.appendingPathComponent("\(name)-\(dark ? "dark" : "light").png"))
    }
}

/// The window's three columns side by side, as the split view lays them out. The real window wraps them in a NavigationSplitView
/// and an inspector, which need a window to lay out.
private struct WindowComposite: View {
    @State var project: SpatialProject
    var session: ProjectSession
    var sidebar: CGFloat = 250
    var inspector: CGFloat = 320

    var body: some View {
        HStack(spacing: 0) {
            SceneSidebar(project: $project, session: session)
                .listStyle(.sidebar)
                .frame(width: sidebar)
            Divider()
            VStack(spacing: 0) {
                switch session.workspace {
                case .room: RoomWorkspace(project: $project, session: session)
                case .playground: PlaygroundView(project: $project, session: session)
                case .haptics: HapticsWorkspace(project: $project, session: session)
                }
                ProjectBottomBar(project: $project, session: session, showHint: false)
            }
            Divider()
            InspectorView(project: $project, session: session)
                .frame(width: inspector)
        }
    }
}

@MainActor
private func silent() -> ProjectSession {
    ProjectSession(engine: UnavailableEngine(reason: "Tests make no sound."), sounds: .silent())
}

private func sampleProject() -> SpatialProject {
    var p = SpatialProject.starter()
    _ = p.addSource()
    _ = p.addBody()
    p.sources[0].name = "Dialogue"
    p.sources[1].name = "Footsteps"
    return p
}

/// A believable finished calibration: a bass bump and a dip at 3 kHz, corrected toward an in-room target.
func sampleCalibration() -> SpeakerCalibration {
    var c = SpeakerCalibration()
    c.gridHz = (0..<121).map { 20 * pow(2, Double($0) / 12) }
    func curve(_ bump: Double, _ dip: Double) -> [Double] {
        c.gridHz.map { hz in
            let o = log2(hz / 1000)
            return 75 + bump * exp(-pow(log2(hz / 60), 2) * 2) - dip * exp(-pow(log2(hz / 3000), 2) * 4) - (hz > 12000 ? (hz - 12000) / 1500 : 0) + 0.6 * sin(o * 7)
        }
    }
    let target = c.gridHz.map { hz in 75 + (hz < 100 ? 4 * (1 - hz / 100) : 0) - (hz > 1000 ? 0.8 * log2(hz / 1000) : 0) }
    c.measuredDB = [curve(9, 6), curve(7, 4)]
    c.targetDB = [target, target]
    c.correctedDB = c.measuredDB.map { m in zip(m, target).map { $0.1 + ($0.0 - $0.1) * 0.25 } }
    c.correctionDB = zip(c.correctedDB, c.measuredDB).map { zip($0.0, $0.1).map { $0.0 - $0.1 } }
    c.speakers = [SpeakerChannelCorrection(filters: Array(repeating: CalibrationFilter(kind: .peak, hz: 60, gainDB: -6, q: 2), count: 5), trimDB: -1.5,
                                           delaySeconds: 0.00042),
                  SpeakerChannelCorrection(filters: Array(repeating: CalibrationFilter(kind: .peak, hz: 3000, gainDB: 3, q: 1.4), count: 4))]
    c.recordings = 5
    c.rejectedRecordings = 1
    c.quality = 0.82
    c.snrDB = 46
    c.consistencyDB = 1.3
    return c
}

@MainActor
@Test func renderKeyScreens() async throws {
    guard screensDirectory != nil else { return }
    // The project window at its default size and at a small laptop size, in the room and the haptics workspace.
    let room = silent()
    try snapshot(WindowComposite(project: sampleProject(), session: room), size: CGSize(width: 1280, height: 780), name: "window-room-default")
    try snapshot(WindowComposite(project: sampleProject(), session: room, sidebar: 220, inspector: 280), size: CGSize(width: 1040, height: 640),
                 name: "window-room-minimum")
    let empty = silent()
    var nothing = SpatialProject.starter()
    nothing.sources = []
    try snapshot(WindowComposite(project: nothing, session: empty), size: CGSize(width: 1280, height: 780), name: "window-room-empty")
    let haptics = silent()
    haptics.workspace = .haptics
    try snapshot(WindowComposite(project: sampleProject(), session: haptics), size: CGSize(width: 1280, height: 780), name: "window-haptics")

    // The inspector, unrolled, on speakers with a calibration, and on headphones with the listener selected.
    var speakers = sampleProject()
    speakers.render.output = .speakers3D
    speakers.render.speakerCalibration = sampleCalibration()
    try snapshot(InspectorView(project: .constant(speakers), session: silent()), size: CGSize(width: 320, height: 2600), name: "inspector-speakers")
    let listener = silent()
    listener.selection = .listener
    try snapshot(InspectorView(project: .constant(sampleProject()), session: listener), size: CGSize(width: 320, height: 2400), name: "inspector-headphones")

    // The bottom bar on its own, wide and narrow.
    try snapshot(ProjectBottomBar(project: .constant(sampleProject()), session: silent(), showHint: true).padding(),
                 size: CGSize(width: 900, height: 190), name: "bottom-bar")

    // Speaker calibration: the set-up step and a finished result.
    var render = RenderSettings()
    render.output = .stereo
    try snapshot(SpeakerCalibrationSheet(render: .constant(render), session: silent()), size: CGSize(width: 620, height: 560), name: "calibration-setup")
    let finished = CalibrationRun(analyser: ScreenAnalyser(), recorder: QuietRoom(), sounds: .silent())
    for _ in 0..<5 { await finished.measureNextPosition() }
    await finished.analyse()
    try snapshot(SpeakerCalibrationSheet(render: .constant(render), session: silent(), run: finished), size: CGSize(width: 620, height: 640),
                 name: "calibration-result")

    // Settings.
    try snapshot(PreferencesView(), size: CGSize(width: 480, height: 420), name: "settings")

    #if MARATHON_SPATIAL_LINKED
    // The game host panel with every feature on, on headphones (the pad speaker's speakers-only state) and on speakers.
    var host = HapticFeelSettings()
    host.character = .weapon
    host.simulationGrips = SimulationGripSettings()
    host.failurePrecursors = PrecursorSettings()
    host.padSpeaker = PadSpeakerSettings()
    var mix = HapticMixSettings()
    var weapons = HapticBusSetting()
    weapons.volumeDB = -4
    mix.setBus(.weapons, weapons)
    host.hapticMix = mix
    for output in [OutputMode.binaural, .stereo] {
        let panel = GameHostPanel(settings: .constant(host), output: .constant(output), sound: [], sampleRate: 48000,
                                  renderProject: {}, alert: { _ in })
        try snapshot(ScrollView { panel.padding() }, size: CGSize(width: 940, height: 1500), name: "game-host-\(output.rawValue)")
    }
    #endif
}

private final class ScreenAnalyser: CalibrationAnalysing, @unchecked Sendable {
    let sampleRate = 48000.0, channels = 2
    let signal = [Float](repeating: 0, count: 960 * 2)
    let recordingFrames = 960
    func add(recording mono: [Float]) throws -> CalibrationTake { CalibrationTake(latencySeconds: 0.012, confidence: 11, snrDB: [44, 47]) }
    func removeLast() {}
    func analyse(target: CalibrationTarget, tiltDBPerOctave: Double) throws -> SpeakerCalibration { sampleCalibration() }
}

private struct QuietRoom: CalibrationRecorder {
    func playAndRecord(_ interleaved: [Float], channels: Int, sampleRate: Double, frames: Int) async throws -> [Float] {
        [Float](repeating: 0, count: frames)
    }
}
