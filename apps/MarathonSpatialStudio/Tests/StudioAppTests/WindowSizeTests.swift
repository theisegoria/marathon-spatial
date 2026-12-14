import AppKit
import StudioKit
import SwiftUI
import Testing
@testable import MarathonSpatialStudio

/// SwiftUI's own minimum and ideal sizes for one view, read from inside a layout pass.
final class SizeReport: @unchecked Sendable {
    var minimum = CGSize.zero
    var ideal = CGSize.zero
    var idealAtWidth = CGSize.zero
    var minimumAtWidth = CGSize.zero
}

/// Passes its one child through unchanged and records what the child asks for.
struct SizeProbe: Layout {
    let report: SizeReport
    let width: CGFloat

    func sizeThatFits(proposal: ProposedViewSize, subviews: Subviews, cache: inout ()) -> CGSize {
        guard let child = subviews.first else { return .zero }
        report.minimum = child.sizeThatFits(.zero)
        report.ideal = child.sizeThatFits(.unspecified)
        report.idealAtWidth = child.sizeThatFits(ProposedViewSize(width: width, height: nil))
        report.minimumAtWidth = child.sizeThatFits(ProposedViewSize(width: width, height: 0))
        return child.sizeThatFits(proposal)
    }

    func placeSubviews(in bounds: CGRect, proposal: ProposedViewSize, subviews: Subviews, cache: inout ()) {
        subviews.first?.place(at: bounds.origin, proposal: ProposedViewSize(bounds.size))
    }
}

struct Measured: CustomStringConvertible {
    var fitting: CGSize
    var minimum: CGSize
    var ideal: CGSize
    var idealAtWidth: CGSize
    var minimumAtWidth: CGSize
    var description: String {
        String(format: "fitting %.0fx%.0f, min %.0fx%.0f, ideal %.0fx%.0f, ideal at width %.0fx%.0f, min at width %.0fx%.0f",
               fitting.width, fitting.height, minimum.width, minimum.height, ideal.width, ideal.height, idealAtWidth.width, idealAtWidth.height,
               minimumAtWidth.width, minimumAtWidth.height)
    }
}

/// Lays the view out in a hosting view that is never put in a window, so nothing is shown.
@MainActor
func measure<V: View>(_ view: V, width: CGFloat = 1280) -> Measured {
    let report = SizeReport()
    let host = NSHostingView(rootView: SizeProbe(report: report, width: width) { view })
    let fitting = host.fittingSize
    host.frame = NSRect(x: 0, y: 0, width: width, height: 820)
    host.layoutSubtreeIfNeeded()
    return Measured(fitting: fitting, minimum: report.minimum, ideal: report.ideal, idealAtWidth: report.idealAtWidth,
                    minimumAtWidth: report.minimumAtWidth)
}

/// The way a window measures its content: a hosting controller (never shown), its view's fitting and intrinsic sizes, and SwiftUI's
/// ideal size for the root. The split view and inspector need the controller to lay out at all.
@MainActor
func measureAsWindowContent<V: View>(_ view: V, width: CGFloat = 1280) -> (fitting: CGSize, intrinsic: CGSize, ideal: CGSize, idealAtWidth: CGSize) {
    let controller = NSHostingController(rootView: view)
    controller.view.frame = NSRect(x: 0, y: 0, width: width, height: 820)
    controller.view.layoutSubtreeIfNeeded()
    let ideal = controller.sizeThatFits(in: CGSize(width: CGFloat.infinity, height: CGFloat.infinity))
    let idealAtWidth = controller.sizeThatFits(in: CGSize(width: width, height: CGFloat.infinity))
    return (controller.view.fittingSize, controller.view.intrinsicContentSize, ideal, idealAtWidth)
}

/// A session on an engine that cannot make sound or open a device.
@MainActor
func silentSession() -> ProjectSession {
    ProjectSession(engine: UnavailableEngine(reason: "Tests make no sound."), sounds: .silent())
}

/// A busier project than the starter, so lists and strips have rows to measure.
func busyProject() -> SpatialProject {
    var p = SpatialProject.starter()
    for _ in 0..<5 { _ = p.addSource() }
    for _ in 0..<3 { _ = p.addBody() }
    return p
}

/// The largest window that fits a 1440x900 screen once the menu bar and Dock take their share.
let screenBudgetHeight: CGFloat = 860

@MainActor
@Test(arguments: [Workspace.room, .playground, .haptics])
func theProjectWindowFitsA1440By900Screen(workspace: Workspace) {
    let session = silentSession()
    session.workspace = workspace
    let size = measure(ProjectWindow(document: .constant(ProjectDocument(project: busyProject())), session: session))
    print("ProjectWindow \(workspace): \(size)")
    let content = measureAsWindowContent(ProjectWindow(document: .constant(ProjectDocument(project: busyProject())), session: session))
    print("ProjectWindow \(workspace) as window content: \(content)")
    #expect(content.fitting.height <= screenBudgetHeight, "\(content)")
    #expect(content.intrinsic.height <= screenBudgetHeight, "\(content)")
    #expect(size.fitting.height <= screenBudgetHeight, "\(size)")
    #expect(size.ideal.height <= screenBudgetHeight, "\(size)")
    #expect(size.idealAtWidth.height <= screenBudgetHeight, "\(size)")
    #expect(size.minimum.height <= screenBudgetHeight, "\(size)")
}

/// The window opened 2069 pt tall because the inspector column asked for its form's whole height (about 1970 to 1995 pt), and
/// AppKit holds a hosted column's ideal height above the window's own size. Each column now asks for no more than the screen has.
@MainActor
@Test(arguments: [OutputMode.binaural, .speakers3D])
func everyColumnAsksForLessThanAScreen(output: OutputMode) {
    let session = silentSession()
    var project = busyProject()
    project.render.output = output
    let inspector = measure(InspectorColumn(project: .constant(project), session: session), width: 320)
    print("inspector column \(output): \(inspector)")
    #expect(inspector.ideal.height <= screenBudgetHeight, "\(inspector)")
    #expect(inspector.idealAtWidth.height <= screenBudgetHeight, "\(inspector)")
    #expect(inspector.fitting.height <= screenBudgetHeight, "\(inspector)")
    #expect(inspector.minimum.height <= 200, "\(inspector)")
    // The bare form is as tall as its rows; this is what the column caps.
    let bare = measure(InspectorView(project: .constant(project), session: session), width: 320)
    #expect(bare.ideal.height > screenBudgetHeight, "the cap is still needed: \(bare)")
    let parts: [(String, AnyView)] = [
        ("sidebar", AnyView(SceneSidebar(project: .constant(project), session: session))),
        ("room", AnyView(RoomWorkspace(project: .constant(project), session: session))),
        ("playground", AnyView(PlaygroundView(project: .constant(project), session: session))),
        ("haptics", AnyView(HapticsWorkspace(project: .constant(project), session: session))),
        ("bottom bar", AnyView(ProjectBottomBar(project: .constant(project), session: session, showHint: true))),
    ]
    let bar = measure(ProjectBottomBar(project: .constant(project), session: session, showHint: true), width: 900)
    #expect(bar.minimum.height <= 400, "the bar at zero width: \(bar)")
    for (name, view) in parts {
        let size = measure(view, width: 900)
        print("part \(name): \(size)")
        #expect(size.ideal.height <= screenBudgetHeight && size.idealAtWidth.height <= screenBudgetHeight, "\(name): \(size)")
        #expect(size.minimumAtWidth.height <= 400, "\(name): \(size)")
    }
}
