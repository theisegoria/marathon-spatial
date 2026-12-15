import Observation
import StudioKit
import SwiftUI

enum Workspace: String, CaseIterable, Identifiable {
    case room, playground, haptics
    var id: String { rawValue }
    var title: String {
        switch self {
        case .room: "Room"
        case .playground: "Playground"
        case .haptics: "Haptics"
        }
    }
    var symbol: String {
        switch self {
        case .room: "square.dashed"
        case .playground: "hammer"
        case .haptics: "gamecontroller"
        }
    }
}

enum EditTool: String, CaseIterable, Identifiable {
    case select, addSource, addBlock, paint, outline, strike
    var id: String { rawValue }
    var title: String {
        switch self {
        case .select: "Select and Move"
        case .addSource: "Add Source"
        case .addBlock: "Add Block"
        case .paint: "Paint Material"
        case .outline: "Edit Outline"
        case .strike: "Strike Bodies"
        }
    }
    var symbol: String {
        switch self {
        case .select: "cursorarrow"
        case .addSource: "speaker.plus"
        case .addBlock: "cube"
        case .paint: "paintbrush.pointed"
        case .outline: "skew"
        case .strike: "hammer"
        }
    }
    /// Pressed with the room focused.
    var key: Character {
        switch self {
        case .select: "v"
        case .addSource: "s"
        case .addBlock: "b"
        case .paint: "p"
        case .outline: "o"
        case .strike: "k"
        }
    }
}

enum SceneSelection: Hashable {
    case room
    case listener
    case source(UUID)
    case body(UUID)
    case block(UUID)
    case wall(Int)
    case floor
    case ceiling
    case bed(UUID)
}

/// State of one window that is not part of the document: tools, transport, meters and the engine.
@MainActor @Observable
final class ProjectSession {
    let engine: SpatialEngine
    /// The interface cues. This window holds them quiet while it plays or measures.
    let sounds: AppSounds

    var workspace = Workspace.room
    var tool = EditTool.select
    var selection: SceneSelection? = .room
    var brush: MaterialID = "concrete"
    var zoom = 1.0
    var showReflections = true
    var maximumDisplayOrder = 3
    var requestDelete = false

    var isImporting = false
    var isExporting = false
    var isEditingMaterials = false
    var isFittingHRTF = false
    var isSettingUpListening = false
    var isCalibratingSpeakers = false
    var isBrowsingHRTF = false
    /// A failure to show. Showing one is the one moment the error cue plays.
    var alert: String? {
        didSet { if alert != nil, oldValue == nil { sounds.play(.error) } }
    }

    var hrtfSets: [HRTFSetInfo] = []
    var isPlaying = false {
        didSet { sounds.hold(.transport, by: self, isPlaying) }
    }
    var isRecordingStrikes = false
    var playhead = 0.0
    var meters = MeterFrame()
    var isConfiguring = false
    var configurationError: String?
    /// Counts finished engine configurations. Views that read from the live engine (a body's modes) key their
    /// queries on it: the engine learns of a new body only once its configuration lands, after the view first asks.
    private(set) var configurationGeneration = 0

    var reflectionPaths: [ReflectionPath] = []
    var isImportingHRTF = false
    var headTracking = false {
        didSet {
            guard headTracking != oldValue else { return }
            if headTracking { headTracker.start(engine: engine) } else { headTracker.stop(engine: engine) }
            headLatency = nil
            if headTracking { engine.resetHeadLatency() }
            // A matched room floor is drier with the head tracked.
            if let project, project.render.matchedRoom != nil { reconfigureNow() }
        }
    }
    /// Motion-to-sound latency while headphone head tracking is on and playing; nil otherwise.
    private(set) var headLatency: HeadLatencyReadout?
    /// Head tracking as the engine was last configured with it.
    private var configuredHeadTracked = false
    let headTracker = HeadTracker()
    /// Headphone head tracking belongs to the binaural output alone.
    var outputIsHeadphones: Bool { (project?.render.output ?? .binaural) == .binaural }
    let cameraTracker = CameraHeadTracker()
    private var cameraRunning = false

    /// The camera runs while the document asks for 3D speakers that follow the head, and only then.
    private func syncCamera(_ render: RenderSettings) {
        let want = render.output == .speakers3D && render.crosstalkSettings.headTracking
        guard want != cameraRunning else { return }
        cameraRunning = want
        if want { cameraTracker.start(engine: engine) } else { cameraTracker.stop(engine: engine) }
    }

    // MARK: A/B compare state

    /// The A/B switch: which side is heard, and the fade between them.
    private(set) var crossfade = ABCrossfade()
    /// The side being heard now (it changes at the silent middle of a switch).
    var listening: ListeningSide { crossfade.live }
    /// The side asked for last.
    var listeningTarget: ListeningSide { crossfade.target }
    /// The gain added to the reference so it is as loud as the processed side, dB.
    private(set) var referenceGainDB = 0.0
    /// The loudness of each side as last measured, LUFS, or nil before a measurement.
    private(set) var measuredLoudness: (processed: Double, reference: Double)?
    private(set) var isMatchingLevels = false
    /// Which inspector section the chain strip asked to show. The inspector scrolls there and clears it.
    var revealInspector: InspectorAnchor?
    private var fadeTask: Task<Void, Never>?
    private var matchTask: Task<Void, Never>?
    /// The document the level match was measured for, minus nothing: any change measures again.
    private var matchedProject: SpatialProject?
    /// Set once A/B has been used in this window, so level matching keeps up with edits from then on.
    private var compareArmed = false

    var canCompare: Bool { (project?.render.supportsReference ?? false) && engine.status.canPlay }

    var strikeImpulseNs = 0.05
    var strikeContactSeconds = 0.001
    var scrapeForceN = 5.0
    var lastStruck: UUID?

    /// The newest document, for tick-driven updates and recording.
    private var project: SpatialProject?
    private var configuredProject: SpatialProject?
    private var configureTask: Task<Void, Never>?
    private var reflectionTask: Task<Void, Never>?
    private var playTask: Task<Void, Never>?
    private var meterTask: Task<Void, Never>?
    private var playbackOrigin = ContinuousClock.now
    private var playbackStart = 0.0
    private var pathLimit = 64
    private var seekTask: Task<Void, Never>?

    init(engine: SpatialEngine = EngineFactory.make(), sounds: AppSounds = .shared) {
        self.engine = engine
        self.sounds = sounds
    }

    isolated deinit { sounds.release(self) }

    /// Holds every cue while a measurement or a head-tracker calibration runs in this window.
    func holdSounds(_ reason: SoundHold, _ on: Bool) { sounds.hold(reason, by: self, on) }

    func start() async {
        hrtfSets = await engine.hrtfSets()
    }

    // MARK: Project changes

    /// Called on every document or drag-preview change.
    func projectChanged(_ project: SpatialProject, pathLimit: Int) {
        self.project = project
        self.pathLimit = pathLimit
        syncCamera(project.render)
        // Headphone head tracking turns the binaural image with the head; speakers stand still, so it stops for them.
        if project.render.output != .binaural, headTracking { headTracking = false }
        // AirPods output has no reference side: fall back to what the document asks for.
        if !project.render.supportsReference, crossfade.target == .reference || crossfade.live == .reference {
            fadeTask?.cancel()
            crossfade.set(.processed)
            engine.setOutputTrim(1)
            configuredProject = nil
        }
        refreshReflections(project)
        if isPlaying { engine.update(ProjectCompiler.frame(project: project, time: playhead)) }
        if compareArmed, project != matchedProject { scheduleLevelMatch() }
        guard needsReconfigure(project) else { return }
        // The limiter, decoder and ambisonic order are fixed when an engine is created, so changing one rebuilds the engine and closes its output.
        if isPlaying, let c = configuredProject,
           c.render.limiter != project.render.limiter || c.render.advancedSettings != project.render.advancedSettings { stop() }
        scheduleConfigure(project)
    }

    /// Poses reach the engine through `update`; only the things below need a reload.
    private func needsReconfigure(_ p: SpatialProject) -> Bool {
        guard let c = configuredProject else { return true }
        return p.room != c.room || p.materials != c.materials || p.physicalMaterials != c.physicalMaterials || p.bodies != c.bodies
            || p.render != c.render || p.clips != c.clips || p.beds != c.beds
            || p.audibleSources.map(\.setupKey) != c.audibleSources.map(\.setupKey)
            || (p.render.matchedRoom != nil && headTracker.isLive != configuredHeadTracked)
    }

    private func scheduleConfigure(_ project: SpatialProject) {
        configureTask?.cancel()
        let engine = engine
        configureTask = Task { [weak self] in
            try? await Task.sleep(for: .milliseconds(120))
            guard !Task.isCancelled, let self else { return }
            self.isConfiguring = true
            defer { self.isConfiguring = false }
            do {
                var configuration = try await ProjectCompiler.configuration(project: self.heard(project), store: .shared,
                                                                            sampleRate: engine.preferredSampleRate)
                configuration.headTracked = self.headTracker.isLive
                guard !Task.isCancelled else { return }
                try await engine.configure(configuration)
                self.configuredProject = project
                self.configuredHeadTracked = configuration.headTracked
                self.configurationGeneration += 1
                self.configurationError = nil
            } catch is CancellationError {
            } catch {
                self.configurationError = error.localizedDescription
            }
        }
    }

    // MARK: A/B compare

    /// The document as the engine should play it for a side: the reference swaps in plain stereo with every output stage off.
    func heard(_ project: SpatialProject, side: ListeningSide? = nil) -> SpatialProject {
        guard (side ?? crossfade.live) == .reference, project.render.supportsReference else { return project }
        var p = project
        p.render = project.render.referenceStereo(matchGainDB: referenceGainDB)
        return p
    }

    /// ⌘B: Processed and Reference, with a fade while playing and an instant swap while stopped.
    func toggleCompare() {
        guard canCompare else { return }
        compareArmed = true
        if matchedProject != project { scheduleLevelMatch(after: .zero) }
        guard isPlaying else {
            crossfade.set(crossfade.target.other)
            reconfigureNow()
            return
        }
        guard crossfade.request(crossfade.target.other), fadeTask == nil else { return }
        runFade()
    }

    /// Steps the fade every few milliseconds. The engine ramps each trim step over one block, so the curve stays smooth.
    private func runFade() {
        let engine = engine
        fadeTask = Task { [weak self] in
            var last = ContinuousClock.now
            while let self, self.crossfade.isSwitching, !Task.isCancelled {
                let now = ContinuousClock.now
                let d = last.duration(to: now)
                last = now
                let swap = self.crossfade.advance(by: Double(d.components.seconds) + Double(d.components.attoseconds) * 1e-18)
                engine.setOutputTrim(self.crossfade.trim)
                if swap {
                    // Silent now: take the other side's settings, again if the target moved meanwhile.
                    repeat {
                        let side = self.crossfade.target
                        await self.configure(side: side)
                        if self.crossfade.target == side { self.crossfade.swapFinished(to: side) }
                    } while self.crossfade.needsAnotherSwap && !Task.isCancelled
                    last = .now
                }
                try? await Task.sleep(for: .milliseconds(4))
            }
            engine.setOutputTrim(1)
            self?.fadeTask = nil
            // Edits made during the switch were held back; play them now.
            if let self, let p = self.project, self.configuredProject != p { self.reconfigureNow() }
        }
    }

    /// Configures the engine for a side straight away, skipping the edit debounce.
    private func configure(side: ListeningSide) async {
        guard let project else { return }
        // A debounced edit landing after this would bring back the old side's settings.
        configureTask?.cancel()
        do {
            var c = try await ProjectCompiler.configuration(project: heard(project, side: side), store: .shared, sampleRate: engine.preferredSampleRate)
            c.headTracked = headTracker.isLive
            try await engine.configure(c)
            configuredProject = project
            configuredHeadTracked = c.headTracked
            configurationGeneration += 1
        } catch {
            configurationError = error.localizedDescription
        }
    }

    private func reconfigureNow() {
        guard let project else { return }
        configuredProject = nil
        configureTask?.cancel()
        scheduleConfigure(project)
    }

    /// Renders three seconds of both sides from the playhead, offline on separate engines, and reads each one's integrated
    /// loudness with the engine's BS.1770 meter. The reference is then played at the processed side's loudness.
    private func scheduleLevelMatch(after delay: Duration = .milliseconds(700)) {
        matchTask?.cancel()
        guard let project, project.render.supportsReference else { return }
        let engine = engine
        let start = playhead
        matchTask = Task { [weak self] in
            try? await Task.sleep(for: delay)
            guard !Task.isCancelled, let self else { return }
            self.isMatchingLevels = true
            defer { self.isMatchingLevels = false }
            do {
                let snapshot = project
                let begin = min(start, max(0, project.timelineSeconds - 3))
                let request = RenderRequest(startSeconds: begin, durationSeconds: 3, blockFrames: 1024,
                                            frame: { ProjectCompiler.frame(project: snapshot, time: $0) },
                                            strikes: project.strikes.filter { $0.timeSeconds >= begin && $0.timeSeconds < begin + 3 }
                                                .sorted { $0.timeSeconds < $1.timeSeconds })
                var reference = project
                reference.render = project.render.referenceStereo()
                let rate = engine.preferredSampleRate
                let a = try await ProjectCompiler.configuration(project: project, store: .shared, sampleRate: rate)
                let b = try await ProjectCompiler.configuration(project: reference, store: .shared, sampleRate: rate)
                guard let processed = try await engine.measureLoudness(a, request),
                      let plain = try await engine.measureLoudness(b, request), !Task.isCancelled else { return }
                self.matchedProject = project
                self.measuredLoudness = (processed, plain)
                let gain = LevelMatch.referenceGainDB(processedLUFS: processed, referenceLUFS: plain)
                guard abs(gain - self.referenceGainDB) > 0.05 else { return }
                self.referenceGainDB = gain
                // The engine ramps the master gain, so a new match while the reference plays is heard as a short glide.
                if self.crossfade.live == .reference, self.fadeTask == nil { self.reconfigureNow() }
            } catch {}
        }
    }

    /// What the room draws. The library's simulator traces what is heard, on its own.
    private func refreshReflections(_ project: SpatialProject) {
        reflectionTask?.cancel()
        let limit = pathLimit
        guard project.render.earlyReflections else {
            reflectionPaths = []
            return
        }
        let order = min(project.render.reflectionOrder, 3)
        let time = playhead
        let draw = showReflections
        reflectionTask = Task.detached(priority: .userInitiated) { [weak self] in
            let frame = ProjectCompiler.frame(project: project, time: time)
            var all: [ReflectionPath] = []
            for source in project.audibleSources {
                guard source.reflections, let pose = frame.sources.first(where: { $0.id == source.id }) else { continue }
                if Task.isCancelled { return }
                let paths = ImageSources.paths(room: project.room, materials: project.materials, source: source, sourcePosition: pose.position,
                                               listener: frame.listenerPosition, maxOrder: order, limit: 256)
                all += paths
            }
            all.sort { $0.levelDB > $1.levelDB }
            let shown = draw ? Array(all.prefix(limit)) : []
            if Task.isCancelled { return }
            await MainActor.run { [weak self] in
                guard !Task.isCancelled else { return }
                self?.reflectionPaths = shown
            }
        }
    }

    // MARK: Transport

    func togglePlayback() {
        if isPlaying { stop() } else { play() }
    }

    func play() {
        guard engine.status.canPlay, let project else { return }
        let engine = engine
        let from = playhead
        playTask = Task { [weak self] in
            do {
                engine.update(ProjectCompiler.frame(project: project, time: from))
                try await engine.play(from: from)
            } catch {
                self?.alert = error.localizedDescription
                return
            }
            guard let self else { return }
            self.isPlaying = true
            self.playbackOrigin = .now
            self.playbackStart = from
            self.firedUpTo = from
            await self.runClock()
        }
    }

    private func runClock() async {
        let hz = max(15, UserDefaults.standard.double(forKey: "meterRefreshHz"))
        var tick = 0
        while isPlaying, !Task.isCancelled {
            let elapsed = playbackOrigin.duration(to: .now)
            let t = playbackStart + Double(elapsed.components.seconds) + Double(elapsed.components.attoseconds) * 1e-18
            playhead = t
            if let project {
                if t >= project.timelineSeconds {
                    stop()
                    playhead = 0
                    break
                }
                engine.update(ProjectCompiler.frame(project: project, time: t))
                fireRecordedStrikes(project, upTo: t)
                // Scripted motion changes the paths with no document edit. About six times a second is enough to draw.
                tick += 1
                if Int(hz / 6) > 0, tick % Int(hz / 6) == 0, project.hasMotion { refreshReflections(project) }
            }
            meters = engine.meters()
            if headTracking, tick % 6 == 0 {
                headTracker.expireStalePose(engine: engine)
                headLatency = headTracker.isLive ? engine.headLatency() : nil
                if headTracker.isLive != configuredHeadTracked, project?.render.matchedRoom != nil, !isConfiguring {
                    reconfigureNow()
                }
            }
            try? await Task.sleep(for: .seconds(1 / hz))
        }
    }

    private var firedUpTo = 0.0
    private func fireRecordedStrikes(_ project: SpatialProject, upTo t: Double) {
        for s in project.strikes where s.timeSeconds > firedUpTo && s.timeSeconds <= t { engine.strike(s) }
        firedUpTo = t
    }

    func stop() {
        isPlaying = false
        playTask?.cancel()
        let engine = engine
        Task { await engine.stop() }
        meters = MeterFrame()
        firedUpTo = playhead
    }

    func seek(to t: Double) {
        let resume = isPlaying || seekTask != nil
        if isPlaying { stop() }
        playhead = max(0, t)
        firedUpTo = playhead
        if let project { projectChanged(project, pathLimit: pathLimit) }
        // A scrub is a stream of seeks: restart once, after it settles.
        seekTask?.cancel()
        seekTask = nil
        guard resume else { return }
        seekTask = Task { [weak self] in
            try? await Task.sleep(for: .milliseconds(150))
            guard !Task.isCancelled else { return }
            self?.seekTask = nil
            self?.play()
        }
    }

    // MARK: Editing helpers

    /// Strike a body now through the library. With recording on, the strike goes on the timeline too.
    func strike(_ body: SoundingBody, u: Double, v: Double, project: inout SpatialProject) {
        let s = Strike(body: body.id, timeSeconds: playhead, u: u, v: v, impulseNs: strikeImpulseNs, contactSeconds: strikeContactSeconds)
        engine.strike(s)
        lastStruck = body.id
        if isRecordingStrikes && isPlaying { project.strikes.append(s) }
    }

    func cycleSelection() {
        guard let project else { return }
        var order: [SceneSelection] = [.listener]
        order += project.sources.map { .source($0.id) }
        order += project.bodies.map { .body($0.id) }
        order += project.room.blocks.map { .block($0.id) }
        order += project.beds.map { .bed($0.id) }
        guard let current = selection, let i = order.firstIndex(of: current) else {
            selection = order.first
            return
        }
        selection = order[(i + 1) % order.count]
    }

    func importClips(_ urls: [URL], into document: Binding<SpatialProject>) {
        Task {
            for url in urls {
                do {
                    let clip = try await ClipStore.shared.importFile(url)
                    if let existing = document.wrappedValue.clips.first(where: { $0.sha256 == clip.sha256 }) {
                        attach(existing, to: document)
                    } else {
                        document.wrappedValue.clips.append(clip)
                        attach(clip, to: document)
                    }
                } catch {
                    alert = error.localizedDescription
                }
            }
        }
    }

    /// A newly imported clip goes straight to the selected source, or to a new one.
    private func attach(_ clip: ClipReference, to document: Binding<SpatialProject>) {
        if case let .source(id)? = selection, let i = document.wrappedValue.sources.firstIndex(where: { $0.id == id }),
           document.wrappedValue.sources[i].content == .none {
            document.wrappedValue.sources[i].content = .clip(clip.id)
            return
        }
        let center = document.wrappedValue.room.centroid
        var s = SoundSource(name: clip.name, position: Vec3(plan: center, y: 1.5), content: .clip(clip.id))
        s.position.x += Double(document.wrappedValue.sources.count) * 0.4
        document.wrappedValue.sources.append(s)
        selection = .source(s.id)
    }
}

private extension SpatialProject {
    var hasMotion: Bool { listener.motion != .still || sources.contains { $0.motion != .still } }
}

private extension SoundSource {
    /// What a source's setup depends on: everything except the pose fields sent per frame.
    var setupKey: SoundSource {
        var s = self
        s.position = .zero
        s.motion = .still
        return s
    }
}
