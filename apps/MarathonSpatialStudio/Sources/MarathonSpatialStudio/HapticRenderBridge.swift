import Foundation
#if MARATHON_SPATIAL_LINKED
import StudioRender
#endif

/// Library calls the inspector needs, available whether or not this build links the library.
enum HapticRenderBridge {
    /// Filters a headphone correction file holds, through the library's parser when linked.
    static func filterCount(_ text: String) -> Int {
        #if MARATHON_SPATIAL_LINKED
        HapticRender.eqFilterCount(text)
        #else
        text.split(whereSeparator: \.isNewline).filter { $0.hasPrefix("Filter") && $0.contains(" ON ") }.count
        #endif
    }
}
