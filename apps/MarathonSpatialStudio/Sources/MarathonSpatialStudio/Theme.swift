import AppKit
import SwiftUI

/// The studio's design tokens: one accent, an 8 pt spacing grid, corner radii, the chart palette and the motion curves. Views use
/// these instead of numbers of their own.
enum Theme {
    /// Calm cyan-blue, a little deeper in light mode so it keeps its contrast on white.
    static let accent = Color(nsColor: NSColor(name: "StudioAccent") { appearance in
        appearance.bestMatch(from: [.darkAqua, .vibrantDark, .accessibilityHighContrastDarkAqua]) != nil
            ? NSColor(srgbRed: 0.40, green: 0.74, blue: 0.93, alpha: 1)
            : NSColor(srgbRed: 0.07, green: 0.47, blue: 0.70, alpha: 1)
    })

    /// Spacing on an 8 pt grid, with a half step for tight clusters.
    enum Space {
        static let hairline: CGFloat = 2
        static let half: CGFloat = 4
        static let one: CGFloat = 8
        static let oneHalf: CGFloat = 12
        static let two: CGFloat = 16
        static let three: CGFloat = 24
        static let four: CGFloat = 32
    }

    enum Radius {
        static let chip: CGFloat = 8
        static let control: CGFloat = 12
        static let panel: CGFloat = 16
        static let bar: CGFloat = 20
    }

    /// Fixed widths that keep numeric readouts from jumping as they change.
    enum Readout {
        static let short: CGFloat = 40
        static let medium: CGFloat = 56
        static let long: CGFloat = 72
    }

    enum Motion {
        static let standard = Animation.smooth(duration: 0.25)
        static let quick = Animation.snappy(duration: 0.18)
    }

    /// One palette for every chart: measured data in the neutral, targets in amber, results in the accent.
    enum Plot {
        static let measured = Color.secondary
        static let target = Color.orange
        static let result = Theme.accent
        static let left = Theme.accent
        static let right = Color.teal
    }

    /// Meter colours: the level bar, and red only past full scale, always with a dB readout beside it.
    enum Meter {
        static let level = Color.green.opacity(0.8)
        static let over = Color.red
    }
}

extension View {
    /// Runs the animation unless the user asked for reduced motion.
    func studioAnimation<V: Equatable>(_ animation: Animation = Theme.Motion.standard, value: V) -> some View {
        modifier(ReducedMotionAnimation(animation: animation, value: value))
    }
}

private struct ReducedMotionAnimation<V: Equatable>: ViewModifier {
    var animation: Animation
    var value: V
    @Environment(\.accessibilityReduceMotion) private var reduceMotion

    func body(content: Content) -> some View {
        content.animation(reduceMotion ? nil : animation, value: value)
    }
}
