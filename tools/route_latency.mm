// SPDX-License-Identifier: Apache-2.0
// Route latency harness: measures an output's presentation latency with a chirp and a microphone (marathon_spatial_latency.h).
//
// THIS TOOL PLAYS SOUND. It is the one program in the library that opens an output, it is built only with
// -DMARATHON_SPATIAL_BUILD_LATENCY_HARNESS=ON, and it refuses to play anything without --play. Run it yourself, at a low volume.
//
//   marathon_spatial_route_latency --play --route NAME [--distance M] [--repeats N] [--channels 1,2] [--low HZ] [--high HZ] [--table FILE]
//
// It plays a 0.25 s logarithmic chirp on the default output (on the listed 1-based channels; all by default) at a host time it chose,
// records the default input with its host time stamps, finds the chirp in the recording by GCC-PHAT, and takes off the input's own
// presentation latency and the sound's flight from the transducer to the microphone (--distance, metres; 343.2 m/s). What is left
// is the output's presentation latency: from the host time the IO cycle hands the first sample to the device until it leaves the
// transducer. The median of the repeats is printed beside Core Audio's own report for the output and, with --table, appended to FILE
// as "route.NAME = SECONDS", the format a host's route table reads. For an actuator route (a controller's haptic channels), give its
// channels and a low band (for example --low 40 --high 400) and hold the microphone against the actuator.
#import <AVFAudio/AVFAudio.h>
#import <Foundation/Foundation.h>

#include <mach/mach_time.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "marathon_spatial/marathon_spatial_latency.h"

namespace {
constexpr double kSpeedOfSound = 343.2;  // m/s in air at 20 degrees C (ISO 9613-1:1993 reference conditions)

struct Recording {
    std::vector<float> samples;
    std::atomic<std::size_t> written{0};
    std::atomic<uint64_t> firstHostTime{0};
};

int usage() {
    std::fprintf(stderr,
                 "usage: marathon_spatial_route_latency --play --route NAME [--distance M] [--repeats N] [--channels 1,2] [--low HZ] [--high HZ] "
                 "[--table FILE]\nThis plays a chirp through the default output; nothing is played without --play.\n");
    return 2;
}
}  // namespace

int main(int argc, char** argv) {
    bool play = false;
    std::string route, table;
    double distance = 0.0, low = 100.0, high = 12000.0;
    int repeats = 5;
    std::vector<int> channels;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        const auto next = [&]() -> const char* { return i + 1 < argc ? argv[++i] : nullptr; };
        if (a == "--play") play = true;
        else if (a == "--route" && i + 1 < argc) route = next();
        else if (a == "--table" && i + 1 < argc) table = next();
        else if (a == "--distance" && i + 1 < argc) distance = std::atof(next());
        else if (a == "--repeats" && i + 1 < argc) repeats = std::clamp(std::atoi(next()), 1, 50);
        else if (a == "--low" && i + 1 < argc) low = std::atof(next());
        else if (a == "--high" && i + 1 < argc) high = std::atof(next());
        else if (a == "--channels" && i + 1 < argc) {
            for (const char* p = next(); p && *p;) {
                channels.push_back(std::atoi(p));
                const char* comma = std::strchr(p, ',');
                p = comma ? comma + 1 : nullptr;
            }
        } else return usage();
    }
    if (!play || route.empty() || !(distance >= 0.0 && distance < 5.0) || !(low > 10.0 && high > low)) return usage();
    @autoreleasepool {
        AVAudioEngine* engine = [[AVAudioEngine alloc] init];
        AVAudioPlayerNode* player = [[AVAudioPlayerNode alloc] init];
        AVAudioFormat* outFormat = [engine.outputNode outputFormatForBus:0];
        AVAudioFormat* inFormat = [engine.inputNode inputFormatForBus:0];
        if (outFormat.channelCount == 0 || inFormat.channelCount == 0 || outFormat.sampleRate <= 0 || inFormat.sampleRate <= 0) {
            std::fprintf(stderr, "no default output or input\n");
            return 1;
        }
        const double outRate = outFormat.sampleRate, inRate = inFormat.sampleRate;
        AVAudioFormat* playFormat = [[AVAudioFormat alloc] initStandardFormatWithSampleRate:outRate channels:outFormat.channelCount];
        [engine attachNode:player];
        NSError* error = nil;
        if (![engine connect:player to:engine.mainMixerNode format:playFormat error:&error]) {
            std::fprintf(stderr, "could not connect the player: %s\n", error.localizedDescription.UTF8String);
            return 1;
        }
        // The chirp, at the output's rate, on the chosen channels.
        const auto chirpFrames = AVAudioFrameCount(0.25 * outRate);
        std::vector<float> chirp(chirpFrames);
        if (ms_latency_chirp(float(outRate), float(low), float(std::min(high, 0.45 * outRate)), chirpFrames, chirp.data()) != MS_OK) return 1;
        AVAudioPCMBuffer* buffer = [[AVAudioPCMBuffer alloc] initWithPCMFormat:playFormat frameCapacity:chirpFrames];
        buffer.frameLength = chirpFrames;
        for (AVAudioChannelCount c = 0; c < playFormat.channelCount; ++c) {
            const bool chosen = channels.empty() || std::find(channels.begin(), channels.end(), int(c) + 1) != channels.end();
            for (AVAudioFrameCount n = 0; n < chirpFrames; ++n) buffer.floatChannelData[c][n] = chosen ? chirp[n] : 0.0f;
        }
        // The reference for GCC-PHAT, at the input's rate.
        const auto refFrames = std::uint32_t(0.25 * inRate);
        std::vector<float> reference(refFrames);
        (void)ms_latency_chirp(float(inRate), float(low), float(std::min(high, 0.45 * inRate)), refFrames, reference.data());
        auto recording = std::make_shared<Recording>();
        recording->samples.assign(std::size_t(inRate * (2.0 + 1.5 * repeats)), 0.0f);
        AVAudioSinkNode* sink = [[AVAudioSinkNode alloc] initWithReceiverBlock:^OSStatus(const AudioTimeStamp* stamp, AVAudioFrameCount frames,
                                                                                          const AudioBufferList* input) {
            Recording& r = *recording;
            if (r.firstHostTime.load(std::memory_order_relaxed) == 0 && (stamp->mFlags & kAudioTimeStampHostTimeValid))
                r.firstHostTime.store(stamp->mHostTime, std::memory_order_release);
            const std::size_t at = r.written.load(std::memory_order_relaxed);
            const auto* data = static_cast<const float*>(input->mBuffers[0].mData);
            const std::size_t count = std::min<std::size_t>(frames, r.samples.size() - at);
            if (data) std::memcpy(r.samples.data() + at, data, count * sizeof(float));
            r.written.store(at + count, std::memory_order_release);
            return noErr;
        }];
        [engine attachNode:sink];
        if (![engine connect:engine.inputNode to:sink format:nil error:&error]) {
            std::fprintf(stderr, "could not connect the input: %s\n", error.localizedDescription.UTF8String);
            return 1;
        }
        if (![engine startAndReturnError:&error]) {
            std::fprintf(stderr, "could not start: %s\n", error.localizedDescription.UTF8String);
            return 1;
        }
        if (![player playAndReturnError:&error]) {
            std::fprintf(stderr, "could not start the player: %s\n", error.localizedDescription.UTF8String);
            [engine stop];
            return 1;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        const double inputLatency = engine.inputNode.presentationLatency, reported = engine.outputNode.presentationLatency;
        std::vector<double> results;
        for (int k = 0; k < repeats; ++k) {
            const uint64_t first = recording->firstHostTime.load(std::memory_order_acquire);
            if (!first) break;
            const uint64_t when = mach_absolute_time() + [AVAudioTime hostTimeForSeconds:0.3];
            [player scheduleBuffer:buffer atTime:[AVAudioTime timeWithHostTime:when] options:0 completionHandler:nil];
            const std::size_t startSample = std::size_t(std::max(0.0, [AVAudioTime secondsForHostTime:when - first] - 0.05) * inRate);
            std::this_thread::sleep_for(std::chrono::milliseconds(1200));
            const std::size_t written = recording->written.load(std::memory_order_acquire);
            if (written <= startSample + refFrames) break;
            float seconds = 0, confidence = 0;
            if (ms_latency_estimate(reference.data(), refFrames, recording->samples.data() + startSample, std::uint32_t(written - startSample),
                                    float(inRate), 0.8f, &seconds, &confidence) != MS_OK || confidence < 3.0f) {
                std::printf("  repeat %d: not found (confidence %.1f)\n", k + 1, confidence);
                continue;
            }
            const double scheduled = [AVAudioTime secondsForHostTime:when - first] - double(startSample) / inRate;
            const double presentation = double(seconds) - scheduled - inputLatency - distance / kSpeedOfSound;
            std::printf("  repeat %d: %.2f ms (confidence %.1f)\n", k + 1, 1000.0 * presentation, confidence);
            results.push_back(presentation);
        }
        [engine stop];
        if (results.empty()) {
            std::fprintf(stderr, "no measurement: raise the volume a little, move the microphone closer, or check the input\n");
            return 1;
        }
        std::sort(results.begin(), results.end());
        const double median = results[results.size() / 2], spread = results.back() - results.front();
        std::printf("route %s: presentation latency %.2f ms (median of %zu, spread %.2f ms); the output reports %.2f ms; input latency %.2f ms\n",
                    route.c_str(), 1000.0 * median, results.size(), 1000.0 * spread, 1000.0 * reported, 1000.0 * inputLatency);
        if (!table.empty()) {
            if (FILE* f = std::fopen(table.c_str(), "a")) {
                std::fprintf(f, "route.%s = %.6f  # chirp %.0f-%.0f Hz, %zu repeats, spread %.2f ms, reported %.2f ms, microphone %.2f m\n", route.c_str(),
                             median, low, high, results.size(), 1000.0 * spread, 1000.0 * reported, distance);
                std::fclose(f);
                std::printf("appended to %s\n", table.c_str());
            }
        }
    }
    return 0;
}
