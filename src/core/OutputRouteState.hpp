// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "marathon_spatial/marathon_spatial_output.h"

namespace mspatial::core {
// Control-thread readback. Keep the last observed format for comparison after a disconnect,
// but never report active conversion or latency for an unavailable route.
inline void routeLost(ms_output_route_info& route) {
    route.events = route.available ? MS_OUTPUT_EVENT_DEVICE_LOST : 0;
    route.available = route.converting = 0;
    route.device_latency_frames = route.converter_latency_frames = 0;
    route.total_latency_seconds = 0;
}

inline void routeReady(ms_output_route_info& route, const ms_output_device_info& device, bool rebuilt) {
    route.events = 0;
    if (rebuilt) {
        route.events |= MS_OUTPUT_EVENT_ROUTE_CHANGED;
        if (route.generation && !route.available) route.events |= MS_OUTPUT_EVENT_RECOVERED;
        if (route.generation && route.device.sample_rate != device.sample_rate) route.events |= MS_OUTPUT_EVENT_RATE_CHANGED;
        ++route.generation;
    }
    if (device.degraded_bluetooth != route.device.degraded_bluetooth)
        route.events |= device.degraded_bluetooth ? MS_OUTPUT_EVENT_BLUETOOTH_DEGRADED : MS_OUTPUT_EVENT_BLUETOOTH_RESTORED;
    route.device = device;
    route.available = 1;
}
} // namespace mspatial::core
