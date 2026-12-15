// SPDX-License-Identifier: Apache-2.0
// Standalone opt-in diagnostic. Core speaker rendering only; no live-output library or production routing.
#import <Foundation/Foundation.h>
#import <AVFoundation/AVFoundation.h>
#import <PHASE/PHASE.h>
#include <mach/mach_time.h>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>
#include "marathon_spatial/marathon_spatial.h"
struct BedState {
    ms_engine* engine{}; uint64_t cursor{};
    std::atomic<double> bassEnergy{0}; std::atomic<uint64_t> bassSamples{0};
    ~BedState() { if (engine) ms_engine_destroy(engine); }
};
struct ProbeStats { std::atomic<uint64_t> callbacks{0}, frames{0}, invalidTime{0}, maxTicks{0}; };
static float noise(uint64_t frame) {
    frame ^= frame >> 30; frame *= 0xbf58476d1ce4e5b9ULL; frame ^= frame >> 27;
    frame *= 0x94d049bb133111ebULL; frame ^= frame >> 31;
    return (float(frame & 0xffff) / 32767.5f - 1.f);
}
static float diagnostic(uint64_t frame, unsigned channel) {
    // A 100 ms tapered burst per 500 ms slot; center 60 Hz diagnostic in slot three tests bass without relying on LFE.
    const unsigned slot = unsigned(frame / 24000) % 12;
    const unsigned within = unsigned(frame % 24000);
    if (slot != channel || within >= 4800) return 0;
    const float window = std::sin(float(M_PI) * within / 4800);
    return .025f * window * window * (channel == 3 ? std::sin(float(2 * M_PI * 60 * frame / 48000.0)) : noise(frame));
}
int main(int argc, const char* argv[]) {
    bool play = false, bed = true; unsigned sources = 12; double seconds = 12;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--play")) play = true;
        else if (!std::strcmp(argv[i], "--mode") && i + 1 < argc) {
            const char* mode = argv[++i];
            if (std::strcmp(mode, "bed") && std::strcmp(mode, "sources")) return 2;
            bed = !std::strcmp(mode, "bed");
        } else if (!std::strcmp(argv[i], "--sources") && i + 1 < argc) sources = unsigned(std::atoi(argv[++i]));
        else if (!std::strcmp(argv[i], "--seconds") && i + 1 < argc) seconds = std::atof(argv[++i]);
        else { std::fprintf(stderr, "Usage: phase_probe [--play] [--mode bed|sources] [--sources 1..64] [--seconds 1..60]\n"); return 2; }
    }
    if (!sources || sources > 64 || !std::isfinite(seconds) || seconds < 1 || seconds > 60) return 2;
    std::printf("PHASE probe mode=%s streams=%u; native_HRTF=0 native_head_tracking=0 native_reverb=0\n", bed ? "7.1.4 ambient bed" : "spatial mono sources", bed ? 1 : sources);
    if (!play) { std::puts("Not playing. Explicit --play is required; no PHASE engine was created."); return 0; }
    @autoreleasepool {
        if (@available(macOS 15.0, *)) {
            PHASEEngine* engine = [[PHASEEngine alloc] initWithUpdateMode:PHASEUpdateModeManual];
            engine.outputSpatializationMode = PHASESpatializationModeAlwaysUseBinaural;
            PHASEListener* listener = [[PHASEListener alloc] initWithEngine:engine];
            listener.automaticHeadTrackingFlags = PHASEAutomaticHeadTrackingFlagOrientation;
            NSError* error = nil;
            if (![engine.rootObject addChild:listener error:&error]) { NSLog(@"Listener: %@", error); return 1; }
            auto layout = [[AVAudioChannelLayout alloc] initWithLayoutTag:kAudioChannelLayoutTag_Atmos_7_1_4];
            auto bedFormat = [[AVAudioFormat alloc] initStandardFormatWithSampleRate:48000 channelLayout:layout];
            auto monoFormat = [[AVAudioFormat alloc] initStandardFormatWithSampleRate:48000 channels:1];
            std::vector<std::unique_ptr<ProbeStats>> statistics;
            NSMutableArray<PHASESoundEvent*>* events = [NSMutableArray array];
            mach_timebase_info_data_t clock{}; mach_timebase_info(&clock);
            const double tickSeconds = double(clock.numer) / clock.denom / 1e9;
            __block uint64_t epoch = 0;
            const unsigned count = bed ? 1 : sources;
            BedState bedState;
            if (bed) {
                ms_engine_desc description; ms_engine_desc_default(&description);
                description.sample_rate = 48000; description.block_frames = 128;
                ms_speaker_layout_preset(MS_SPEAKERS_7_1_4, &description.speakers);
                description.max_sources = 12; description.max_buffers = 12;
                if (ms_engine_create(&description, &bedState.engine) != MS_OK) return 1;
                std::vector<float> pcm(288000);
                for (unsigned channel = 0; channel < 12; ++channel) {
                    for (unsigned frame = 0; frame < pcm.size(); ++frame) pcm[frame] = diagnostic(frame, channel);
                    ms_buffer buffer{}; ms_source source{};
                    if (ms_buffer_create(bedState.engine, pcm.data(), unsigned(pcm.size()), 1, 48000, &buffer) != MS_OK ||
                        ms_source_create(bedState.engine, &source) != MS_OK ||
                        ms_source_set_buffer(bedState.engine, source, buffer, 0, 1) != MS_OK) return 1;
                    const auto speaker = description.speakers.speakers[channel];
                    // The 60 Hz diagnostic is a full-range center source, not an LFE-only feed.
                    const float az = (channel == 3 ? 0 : speaker.azimuth_degrees) * float(M_PI / 180);
                    const float elevation = (channel == 3 ? 0 : speaker.elevation_degrees) * float(M_PI / 180);
                    ms_source_set_pose(bedState.engine, source, {-std::sin(az)*std::cos(elevation), std::sin(elevation), -std::cos(az)*std::cos(elevation)}, {0,0,0});
                    ms_source_play(bedState.engine, source, 0);
                }
                ms_engine_commit(bedState.engine);
            }
            BedState* bedPointer = &bedState;
            // L,R,C,LFE,Ls,Rs,Rls,Rrs,Vhl,Vhr,Ltr,Rtr, in the SDK's Atmos 7.1.4 order.
            ms_speaker_layout probeLayout{}; ms_speaker_layout_preset(MS_SPEAKERS_7_1_4, &probeLayout);
            for (unsigned index = 0; index < count; ++index) {
                NSString* mixerID = [NSString stringWithFormat:@"mixer-%u", index];
                NSString* assetID = [NSString stringWithFormat:@"probe-%u", index];
                PHASEMixerDefinition* mixer = nil;
                PHASEMixerParameters* parameters = [PHASEMixerParameters new];
                if (bed) {
                    mixer = [[PHASEAmbientMixerDefinition alloc] initWithChannelLayout:layout orientation:simd_quaternion(0.f, (simd_float3){0,1,0}) identifier:mixerID];
                    [parameters addAmbientMixerParametersWithIdentifier:mixerID listener:listener];
                } else {
                    auto pipeline = [[PHASESpatialPipeline alloc] initWithFlags:PHASESpatialPipelineFlagDirectPathTransmission];
                    mixer = [[PHASESpatialMixerDefinition alloc] initWithSpatialPipeline:pipeline identifier:mixerID];
                    PHASESource* source = [[PHASESource alloc] initWithEngine:engine];
                    simd_float4x4 transform = matrix_identity_float4x4;
                    const unsigned channel = index % 12;
                    const float az = (channel == 3 ? 0 : probeLayout.speakers[channel].azimuth_degrees) * float(M_PI / 180);
                    const float elevation = (channel == 3 ? 0 : probeLayout.speakers[channel].elevation_degrees) * float(M_PI / 180);
                    transform.columns[3] = (simd_float4){-std::sin(az) * std::cos(elevation), std::sin(elevation), -std::cos(az) * std::cos(elevation), 1};
                    source.transform = transform;
                    if (![engine.rootObject addChild:source error:&error]) { NSLog(@"Source: %@", error); return 1; }
                    [parameters addSpatialMixerParametersWithIdentifier:mixerID source:source listener:listener];
                }
                auto node = [[PHASEPullStreamNodeDefinition alloc] initWithMixerDefinition:mixer format:bed ? bedFormat : monoFormat identifier:@"pull"];
                node.normalize = NO;
                if (![engine.assetRegistry registerSoundEventAssetWithRootNode:node identifier:assetID error:&error]) { NSLog(@"Asset: %@", error); return 1; }
                PHASESoundEvent* event = [[PHASESoundEvent alloc] initWithEngine:engine assetIdentifier:assetID mixerParameters:parameters error:&error];
                if (!event || !event.pullStreamNodes[@"pull"]) { NSLog(@"Pull event: %@", error); return 1; }
                statistics.push_back(std::make_unique<ProbeStats>());
                ProbeStats* stats = statistics.back().get();
                event.pullStreamNodes[@"pull"].renderBlock = ^OSStatus(BOOL* silence, const AudioTimeStamp* time, AVAudioFrameCount frames, AudioBufferList* output) {
                    const uint64_t begin = mach_absolute_time();
                    const bool valid = time && (time->mFlags & kAudioTimeStampHostTimeValid) && time->mHostTime >= epoch;
                    if (!valid) stats->invalidTime.fetch_add(1, std::memory_order_relaxed);
                    const uint64_t first = valid ? uint64_t((time->mHostTime - epoch) * tickSeconds * 48000) : 0;
                    *silence = !valid;
                    if (bed) {
                        float* planes[12]{};
                        if (output->mNumberBuffers != 12) return kAudio_ParamError;
                        for (unsigned c = 0; c < 12; ++c) {
                            if (!output->mBuffers[c].mData || output->mBuffers[c].mDataByteSize < frames * sizeof(float)) return kAudio_ParamError;
                            planes[c] = static_cast<float*>(output->mBuffers[c].mData);
                        }
                        // Exactly one engine render advances the bed timeline per PHASE pull. No native HRTF/head tracking.
                        ms_engine_render_speakers(bedPointer->engine, planes, frames);
                        double energy = 0; uint64_t samples = 0;
                        for (unsigned f = 0; f < frames; ++f) {
                            const uint64_t sample = bedPointer->cursor + f;
                            if ((sample / 24000) % 12 == 3 && sample % 24000 < 4800) {
                                for (unsigned c = 0; c < 12; ++c) energy += double(planes[c][f]) * planes[c][f];
                                ++samples;
                            }
                        }
                        bedPointer->cursor += frames;
                        bedPointer->bassEnergy.store(bedPointer->bassEnergy.load() + energy);
                        bedPointer->bassSamples.fetch_add(samples);
                        *silence = NO;
                    } else for (unsigned b = 0; b < output->mNumberBuffers; ++b) {
                        auto* samples = static_cast<float*>(output->mBuffers[b].mData);
                        const unsigned available = output->mBuffers[b].mDataByteSize / sizeof(float);
                        if (!samples || available < frames) return kAudio_ParamError;
                        for (unsigned f = 0; f < frames; ++f)
                            samples[f] = valid ? diagnostic(first + f, bed ? b : index % 12) / (bed ? 1.f : std::sqrt(float((sources + 11) / 12))) : 0;
                    }
                    stats->callbacks.fetch_add(1, std::memory_order_relaxed); stats->frames.fetch_add(frames, std::memory_order_relaxed);
                    const uint64_t ticks = mach_absolute_time() - begin;
                    uint64_t old = stats->maxTicks.load(std::memory_order_relaxed);
                    while (ticks > old && !stats->maxTicks.compare_exchange_weak(old, ticks, std::memory_order_relaxed)) {}
                    return noErr;
                };
                [events addObject:event];
            }
            epoch = mach_absolute_time();
            if (![engine startAndReturnError:&error]) { NSLog(@"Engine: %@", error); return 1; }
            // Manual mode commits all starts in one update; every pull uses the same host-clock epoch, never increments a shared simulation clock.
            for (PHASESoundEvent* event in events) [event startWithCompletion:nil];
            [engine update];
            std::printf("requested_spatial_mode=%ld requested_tracking_flags=%lu personalized_profile=UNKNOWN tracking_active=UNKNOWN\n", (long)engine.outputSpatializationMode, (unsigned long)listener.automaticHeadTrackingFlags);
            const double end = [NSDate timeIntervalSinceReferenceDate] + seconds;
            while ([NSDate timeIntervalSinceReferenceDate] < end) {
                [engine update]; [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:1.0/120]];
            }
            unsigned eventIndex = 0;
            for (PHASESoundEvent* event in events) {
                std::printf("event=%u prepare_state=%ld rendering_state=%ld pull_nodes=%lu\n", eventIndex++, (long)event.prepareState,
                            (long)event.renderingState, (unsigned long)event.pullStreamNodes.count);
                [event stopAndInvalidate];
            }
            [engine update]; [engine stop];
            for (unsigned i = 0; i < statistics.size(); ++i) {
                auto& s = *statistics[i];
                std::printf("stream=%u callbacks=%llu frames=%llu invalid_host_time=%llu maximum_signal_callback_us=%.3f\n", i,
                    (unsigned long long)s.callbacks.load(), (unsigned long long)s.frames.load(),
                    (unsigned long long)s.invalidTime.load(), s.maxTicks.load() * tickSeconds * 1e6);
            }
            if (bed) {
                const uint64_t samples = bedState.bassSamples.load();
                const double rms = samples ? std::sqrt(bedState.bassEnergy.load() / samples) : 0;
                std::printf("bed_60hz_pre_phase_rms=%.9f observed_frames=%llu bass_present_pre_phase=%s bass_preserved_at_device=UNKNOWN\n", rms,
                    (unsigned long long)samples, samples && rms > 1e-6 ? "yes" : "not_observed");
            }
            std::puts("Readback confirms requested settings only. Personalization, actual tracking, PHASE renderer CPU and audible spatialization remain unverified.");
        } else { std::fprintf(stderr, "Pull-stream probe requires macOS 15 or later.\n"); return 1; }
    }
    return 0;
}
