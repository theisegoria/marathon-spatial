// SPDX-License-Identifier: Apache-2.0
// Live output on a Core Audio device. The HAL's I/O thread calls render directly: time-constraint priority, one block per
// cycle, no intermediate thread or queue. The thread joins the device's audio workgroup, so the scheduler sees its deadline
// and keeps it on a performance core. Nothing here runs until ms_output_start.
#include <CoreAudio/CoreAudio.h>
#include <os/workgroup.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <memory>
#include <vector>
#include <string>
#include <cstdio>
#include <cmath>
#include "OutputResampler.hpp"
#include "OutputRouteState.hpp"

#include "DeviceChannels.hpp"
#include "WorkgroupJoin.hpp"
#include "marathon_spatial/marathon_spatial_output.h"

struct ms_output {
    ms_engine* engine{};
    bool configured{}, desiredRunning{}, allowConversion{}, converting{};
    ms_output* child{};
    std::string pinnedUID;
    bool followsDefault{};
    ms_output_route_info route{};
    double sampleRate{};
    mspatial::core::OutputResampler converter;
    std::vector<float> convertedMemory;
    std::vector<float*> converted, renderPlanes;
    unsigned fadeFrames{}, fadePosition{}, fadeOutPosition{};
    std::atomic<bool> fadeOut{false}, fadedOut{false};

    AudioObjectID device{kAudioObjectUnknown};
    AudioDeviceIOProcID proc{};
    os_workgroup_t workgroup{};
    os_workgroup_join_token_s token{};
    mspatial::core::WorkgroupJoin join;  // Belongs to the device thread; reset only while that thread is stopped.
    std::vector<float> left, right;
    std::vector<float> channelMemory;  // One maxFrames run per engine channel, for a speaker engine on a device with room for it.
    std::vector<float*> channels;
    std::uint32_t deviceChannels{}, engineChannels{2};
    // 2.1: a stereo engine's left, right and subwoofer, mapped onto the device's channels (the rest point at silence).
    std::int32_t subChannel{-1};
    std::vector<float> sub, zeros;
    std::vector<const float*> deviceMap;
    bool running{};
    bool listening{};
    // Apple's spatial mixer as the last stage: the speaker engine's bed becomes binaural for a stereo device. Set only while stopped.
    ms_apple_spatial* apple{};
    std::vector<float> appleMemory;
    std::vector<float*> appleChannels;
    std::uint32_t maxFrames{};
    std::atomic<bool> joined{false}, wantLeave{false}, alive{true}, rateChanged{false};
    std::atomic<std::uint64_t> callbacks{0}, overruns{0};
    std::atomic<std::uint32_t> bufferFrames{0}, joinedOnce{0}, latency{0};
};

namespace {

AudioObjectPropertyAddress address(AudioObjectPropertySelector selector, AudioObjectPropertyScope scope = kAudioObjectPropertyScopeGlobal) {
    return {selector, scope, kAudioObjectPropertyElementMain};
}

template <class T>
OSStatus getProperty(AudioObjectID object, AudioObjectPropertySelector selector, AudioObjectPropertyScope scope, T& value) {
    const AudioObjectPropertyAddress a = address(selector, scope);
    UInt32 size = sizeof value;
    return AudioObjectGetPropertyData(object, &a, 0, nullptr, &size, &value);
}

OSStatus deviceListener(AudioObjectID, UInt32 count, const AudioObjectPropertyAddress* addresses, void* user) {
    auto* o = static_cast<ms_output*>(user);
    for (UInt32 i = 0; i < count; ++i) {
        if (addresses[i].mSelector == kAudioDeviceProcessorOverload) o->overruns.fetch_add(1, std::memory_order_relaxed);
        if (addresses[i].mSelector == kAudioDevicePropertyDeviceIsAlive) o->alive.store(false, std::memory_order_relaxed);
        if (addresses[i].mSelector == kAudioDevicePropertyNominalSampleRate || addresses[i].mSelector == kAudioDevicePropertyStreamConfiguration) o->rateChanged.store(true, std::memory_order_relaxed);
    }
    return noErr;
}

constexpr AudioObjectPropertySelector kWatched[] = {kAudioDeviceProcessorOverload, kAudioDevicePropertyDeviceIsAlive, kAudioDevicePropertyNominalSampleRate, kAudioDevicePropertyStreamConfiguration};

OSStatus ioProc(AudioObjectID, const AudioTimeStamp* now, const AudioBufferList*, const AudioTimeStamp*, AudioBufferList* output, const AudioTimeStamp* outputTime, void* user) {
    auto* o = static_cast<ms_output*>(user);
    if (!o->joined.load(std::memory_order_relaxed) && !o->wantLeave.load(std::memory_order_relaxed) && o->workgroup) {
        const mspatial::core::WorkgroupJoin::Result result = o->join.step([o] { return os_workgroup_join(o->workgroup, &o->token); });
        if (result == mspatial::core::WorkgroupJoin::Result::Joined) {
            o->joined.store(true, std::memory_order_release);
            o->joinedOnce.store(1, std::memory_order_relaxed);
        } else if (result == mspatial::core::WorkgroupJoin::Result::AlreadyMember) {  // The HAL has already put this thread in the group.
            o->joinedOnce.store(1, std::memory_order_relaxed);
        }
    }
    if (o->wantLeave.load(std::memory_order_acquire) && o->joined.load(std::memory_order_relaxed)) {
        os_workgroup_leave(o->workgroup, &o->token);  // A thread must leave from itself.
        o->joined.store(false, std::memory_order_release);
    }
    o->callbacks.fetch_add(1, std::memory_order_relaxed);
    if (!output || output->mNumberBuffers == 0) return noErr;
    const AudioBuffer& first = output->mBuffers[0];
    const UInt32 stride = std::max<UInt32>(first.mNumberChannels, 1);
    const UInt32 frames = first.mDataByteSize / (sizeof(float) * stride);
    o->bufferFrames.store(frames, std::memory_order_relaxed);
    if (frames > o->maxFrames || !o->alive.load(std::memory_order_relaxed) || o->rateChanged.load(std::memory_order_relaxed)) {  // Silence is the only honest answer.
        for (UInt32 b = 0; b < output->mNumberBuffers; ++b) std::memset(output->mBuffers[b].mData, 0, output->mBuffers[b].mDataByteSize);
        return noErr;
    }
    float* left = o->left.data();
    float* right = o->right.data();
    // Head latency: the cycle's start (inNow), when its first frame passes to the hardware (inOutputTime), and the device, stream and
    // safety offset latency after that (AudioDeviceIOBlock; kAudioDevicePropertyLatency, kAudioStreamPropertyLatency,
    // kAudioDevicePropertySafetyOffset).
    if (now && (now->mFlags & kAudioTimeStampHostTimeValid))
        ms_engine_set_render_timing(o->engine, now->mHostTime,
                                    outputTime && (outputTime->mFlags & kAudioTimeStampHostTimeValid) ? outputTime->mHostTime : 0,
                                    static_cast<uint32_t>(std::ceil(o->latency.load(std::memory_order_relaxed) *
                                        ms_engine_sample_rate(o->engine) / o->sampleRate)) +
                                        (o->converting ? o->converter.delayInputFrames() : 0));
    auto render = [o, left, right](unsigned count) {
        if (o->apple) {
            ms_engine_render_speakers(o->engine, o->appleChannels.data(), count);
            if (ms_apple_spatial_process(o->apple, o->appleChannels.data(), count, left, right) != MS_OK) {
                std::fill_n(left, count, 0); std::fill_n(right, count, 0);
            }
        } else if (o->subChannel < 0 && o->engineChannels > 2) ms_engine_render_speakers(o->engine, o->channels.data(), count);
        else if (o->subChannel >= 0) ms_engine_render_2_1(o->engine, left, right, o->sub.data(), count);
        else ms_engine_render(o->engine, left, right, count);
    };
    if (o->converting) {
        o->converter.process(o->converted.data(), frames, o->renderPlanes.data(), render);
    } else render(frames);
    auto& planes = o->converting ? o->converted : o->renderPlanes;
    for (unsigned i = 0; i < frames && o->fadePosition < o->fadeFrames; ++i) {
        const float gain = float(++o->fadePosition) / o->fadeFrames;
        for (auto* plane : planes) plane[i] *= gain;
    }
    if (o->fadeOut.load(std::memory_order_acquire)) {
        for (unsigned i = 0; i < frames; ++i) {
            const float gain = o->fadeOutPosition < o->fadeFrames ? 1.f - float(++o->fadeOutPosition) / o->fadeFrames : 0.f;
            for (auto* plane : planes) plane[i] *= gain;
        }
        if (o->fadeOutPosition >= o->fadeFrames) o->fadedOut.store(true, std::memory_order_release);
    }
    left = planes[0]; right = planes[1];
    if (o->subChannel < 0 && o->engineChannels > 2 && !o->apple) {
        mspatial::core::writeDeviceChannels(planes.data(), o->engineChannels, frames, *output); return noErr;
    }
    if (o->subChannel >= 0 && !o->apple) {
        for (unsigned c = 0; c < o->deviceMap.size(); ++c) {
            if (o->deviceMap[c] == o->left.data()) o->deviceMap[c] = left;
            else if (o->deviceMap[c] == o->right.data()) o->deviceMap[c] = right;
            else if (int(c) == o->subChannel) o->deviceMap[c] = planes[2];
        }
        mspatial::core::writeDeviceChannels(o->deviceMap.data(), unsigned(o->deviceMap.size()), frames, *output); return noErr;
    }
    if (stride >= 2) {
        auto* out = static_cast<float*>(first.mData);
        std::memset(out, 0, first.mDataByteSize);
        for (UInt32 i = 0; i < frames; ++i) {
            out[i * stride] = left[i];
            out[i * stride + 1] = right[i];
        }
        for (UInt32 b = 1; b < output->mNumberBuffers; ++b) std::memset(output->mBuffers[b].mData, 0, output->mBuffers[b].mDataByteSize);
    } else {
        for (UInt32 b = 0; b < output->mNumberBuffers; ++b) {
            if (b < 2) std::memcpy(output->mBuffers[b].mData, b == 0 ? left : right, frames * sizeof(float));
            else std::memset(output->mBuffers[b].mData, 0, output->mBuffers[b].mDataByteSize);
        }
        if (output->mNumberBuffers == 1) {  // A mono device gets the mid signal.
            auto* out = static_cast<float*>(first.mData);
            for (UInt32 i = 0; i < frames; ++i) out[i] = 0.5f * (left[i] + right[i]);
        }
    }
    return noErr;
}

std::uint32_t outputChannels(AudioObjectID device) {
    const AudioObjectPropertyAddress a = address(kAudioDevicePropertyStreamConfiguration, kAudioObjectPropertyScopeOutput);
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(device, &a, 0, nullptr, &size) != noErr || size < sizeof(AudioBufferList)) return 0;
    std::vector<unsigned char> bytes(size);
    if (AudioObjectGetPropertyData(device, &a, 0, nullptr, &size, bytes.data()) != noErr) return 0;
    const auto* list = reinterpret_cast<const AudioBufferList*>(bytes.data());
    std::uint32_t total = 0;
    for (UInt32 b = 0; b < list->mNumberBuffers; ++b) total += list->mBuffers[b].mNumberChannels;
    return total;
}

ms_status resolveDevice(const char* uid, AudioObjectID& device) {
    if (!uid) {
        const AudioObjectPropertyAddress a = address(kAudioHardwarePropertyDefaultOutputDevice);
        UInt32 size = sizeof device;
        if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &a, 0, nullptr, &size, &device) != noErr || device == kAudioObjectUnknown) return MS_ERR_DEVICE;
        return MS_OK;
    }
    CFStringRef string = CFStringCreateWithCString(nullptr, uid, kCFStringEncodingUTF8);
    if (!string) return MS_ERR_INVALID_ARGUMENT;
    const AudioObjectPropertyAddress a = address(kAudioHardwarePropertyTranslateUIDToDevice);
    UInt32 size = sizeof device;
    const OSStatus status = AudioObjectGetPropertyData(kAudioObjectSystemObject, &a, sizeof string, &string, &size, &device);
    CFRelease(string);
    return status == noErr && device != kAudioObjectUnknown ? MS_OK : MS_ERR_NOT_FOUND;
}

}  // namespace

extern "C" {

ms_status ms_output_default_sample_rate(float* sampleRate) {
    if (!sampleRate) return MS_ERR_INVALID_ARGUMENT;
    AudioObjectID device = kAudioObjectUnknown;
    if (const ms_status status = resolveDevice(nullptr, device); status != MS_OK) return status;
    Float64 rate = 0.0;
    if (getProperty(device, kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal, rate) != noErr) return MS_ERR_DEVICE;
    *sampleRate = static_cast<float>(rate);
    return MS_OK;
}

}  // extern "C"

namespace {
// The device's preferred output channel layout, or empty.
std::vector<unsigned char> preferredLayout(AudioObjectID device) {
    const AudioObjectPropertyAddress a = address(kAudioDevicePropertyPreferredChannelLayout, kAudioObjectPropertyScopeOutput);
    UInt32 size = 0;
    if (!AudioObjectHasProperty(device, &a) || AudioObjectGetPropertyDataSize(device, &a, 0, nullptr, &size) != noErr ||
        size < offsetof(AudioChannelLayout, mChannelDescriptions))
        return {};
    std::vector<unsigned char> bytes(size);
    if (AudioObjectGetPropertyData(device, &a, 0, nullptr, &size, bytes.data()) != noErr) return {};
    return bytes;
}
// left, right, sub as device channels, or false.
bool stereoSub(AudioObjectID device, std::uint32_t channels, std::uint32_t& left, std::uint32_t& right, std::uint32_t& sub) {
    if (channels < 3 || channels > 64) return false;
    const auto bytes = preferredLayout(device);
    return mspatial::core::stereoSubFromChannelLayout(bytes.empty() ? nullptr : reinterpret_cast<const AudioChannelLayout*>(bytes.data()), channels,
                                                      left, right, sub);
}
}  // namespace

extern "C" {

ms_status ms_output_device_sub_channel(const char* uid, int32_t* channel) {
    if (!channel) return MS_ERR_INVALID_ARGUMENT;
    *channel = -1;
    AudioObjectID device = kAudioObjectUnknown;
    if (const ms_status status = resolveDevice(uid, device); status != MS_OK) return status;
    std::uint32_t left, right, sub;
    if (stereoSub(device, outputChannels(device), left, right, sub)) *channel = static_cast<int32_t>(sub);
    return MS_OK;
}

ms_status ms_output_device_layout(const char* uid, ms_speaker_layout* layout) {
    if (!layout) return MS_ERR_INVALID_ARGUMENT;
    AudioObjectID device = kAudioObjectUnknown;
    if (const ms_status status = resolveDevice(uid, device); status != MS_OK) return status;
    const std::uint32_t channels = outputChannels(device);
    if (channels == 0) return MS_ERR_DEVICE;
    const AudioObjectPropertyAddress a = address(kAudioDevicePropertyPreferredChannelLayout, kAudioObjectPropertyScopeOutput);
    UInt32 size = 0;
    if (AudioObjectHasProperty(device, &a) && AudioObjectGetPropertyDataSize(device, &a, 0, nullptr, &size) == noErr &&
        size >= offsetof(AudioChannelLayout, mChannelDescriptions)) {
        std::vector<unsigned char> bytes(size);
        if (AudioObjectGetPropertyData(device, &a, 0, nullptr, &size, bytes.data()) == noErr &&
            mspatial::core::speakerLayoutFromChannelLayout(*reinterpret_cast<const AudioChannelLayout*>(bytes.data()), channels, *layout))
            return MS_OK;
    }
    if (channels == 2) return ms_speaker_layout_preset(MS_SPEAKERS_STEREO, layout);
    return MS_ERR_NOT_FOUND;
}

static ms_status createDevice(ms_engine* engine, AudioObjectID device, ms_output** output, bool conversion) {
    if (!engine || !output) return MS_ERR_INVALID_ARGUMENT;
    auto o = std::make_unique<ms_output>();
    o->engine = engine;
    o->device = device;

    Float64 rate = 0.0;
    if (getProperty(o->device, kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal, rate) != noErr) return MS_ERR_DEVICE;
    if (!std::isfinite(rate) || rate < 8000 || rate > 384000) return MS_ERR_UNSUPPORTED;
    o->sampleRate = rate;
    o->converting = static_cast<float>(rate) != ms_engine_sample_rate(engine);
    if (o->converting && !conversion) return MS_ERR_RATE_MISMATCH;

    // A hardware cycle of one block if the device allows it, so each callback renders exactly one block.
    const UInt32 block = ms_engine_block_frames(engine);
    AudioValueRange range{};
    if (getProperty(o->device, kAudioDevicePropertyBufferFrameSizeRange, kAudioObjectPropertyScopeGlobal, range) != noErr) return MS_ERR_DEVICE;
    UInt32 frames = static_cast<UInt32>(std::clamp<Float64>(block, range.mMinimum, range.mMaximum));
    const AudioObjectPropertyAddress bufferSize = address(kAudioDevicePropertyBufferFrameSize);
    AudioObjectSetPropertyData(o->device, &bufferSize, 0, nullptr, sizeof frames, &frames);  // A refusal only costs a little FIFO.

    o->maxFrames = static_cast<std::uint32_t>(std::clamp<Float64>(range.mMaximum, 256.0, 16384.0));
    o->left.resize(o->maxFrames);
    o->right.resize(o->maxFrames);

    UInt32 deviceLatency = 0, safety = 0;
    (void)getProperty(o->device, kAudioDevicePropertyLatency, kAudioObjectPropertyScopeOutput, deviceLatency);
    (void)getProperty(o->device, kAudioDevicePropertySafetyOffset, kAudioObjectPropertyScopeOutput, safety);
    UInt32 streamsBytes = 0;
    const AudioObjectPropertyAddress streams = address(kAudioDevicePropertyStreams, kAudioObjectPropertyScopeOutput);
    UInt32 streamLatency = 0;
    if (AudioObjectGetPropertyDataSize(o->device, &streams, 0, nullptr, &streamsBytes) == noErr && streamsBytes >= sizeof(AudioStreamID)) {
        std::vector<AudioStreamID> ids(streamsBytes / sizeof(AudioStreamID));
        if (AudioObjectGetPropertyData(o->device, &streams, 0, nullptr, &streamsBytes, ids.data()) == noErr) {
            for (auto stream : ids) {
                AudioStreamBasicDescription format{};
                if (getProperty(stream, kAudioStreamPropertyVirtualFormat, kAudioObjectPropertyScopeGlobal, format) != noErr ||
                    format.mFormatID != kAudioFormatLinearPCM || format.mBitsPerChannel != 32 ||
                    !(format.mFormatFlags & kAudioFormatFlagIsFloat) || (format.mFormatFlags & kAudioFormatFlagIsBigEndian))
                    return MS_ERR_UNSUPPORTED;
                UInt32 latency = 0;
                (void)getProperty(stream, kAudioStreamPropertyLatency, kAudioObjectPropertyScopeGlobal, latency);
                streamLatency = std::max(streamLatency, latency);
            }
        }
    } else {
        return MS_ERR_DEVICE;  // No output streams.
    }
    o->latency.store(deviceLatency + safety + streamLatency, std::memory_order_relaxed);
    o->deviceChannels = outputChannels(o->device);
    // A speaker engine gets a channel per speaker when the device has them all; anything else plays stereo, folded down if need be.
    const std::uint32_t speakers = ms_engine_output_channels(engine);
    if (speakers > 2 && o->deviceChannels >= speakers) {
        o->engineChannels = speakers;
        o->channelMemory.resize(static_cast<std::size_t>(speakers) * o->maxFrames);
        for (std::uint32_t c = 0; c < speakers; ++c) o->channels.push_back(o->channelMemory.data() + static_cast<std::size_t>(c) * o->maxFrames);
    }
    std::uint32_t left, right, sub;
    if (speakers <= 2 && stereoSub(o->device, o->deviceChannels, left, right, sub)) {
        o->subChannel = static_cast<std::int32_t>(sub);
        o->engineChannels = 3;
        o->sub.resize(o->maxFrames);
        o->zeros.assign(o->maxFrames, 0.0f);
        o->deviceMap.assign(o->deviceChannels, o->zeros.data());
        o->deviceMap[left] = o->left.data();
        o->deviceMap[right] = o->right.data();
        o->deviceMap[sub] = o->sub.data();
    }

    if (o->subChannel < 0 && o->engineChannels > 2) o->renderPlanes = o->channels;
    else { o->renderPlanes = {o->left.data(), o->right.data()}; if (o->subChannel >= 0) o->renderPlanes.push_back(o->sub.data()); }
    if (o->converting) {
        o->converter.configure(ms_engine_sample_rate(engine), rate, unsigned(o->renderPlanes.size()));
        o->convertedMemory.resize(o->maxFrames * o->renderPlanes.size());
        for (unsigned c = 0; c < o->renderPlanes.size(); ++c) o->converted.push_back(o->convertedMemory.data() + c * o->maxFrames);
    }
    os_workgroup_t workgroup = nullptr;
    if (getProperty(o->device, kAudioDevicePropertyIOThreadOSWorkgroup, kAudioObjectPropertyScopeGlobal, workgroup) == noErr) o->workgroup = workgroup;
    if (AudioDeviceCreateIOProcID(o->device, ioProc, o.get(), &o->proc) != noErr) {
        if (o->workgroup) os_release(o->workgroup);
        return MS_ERR_DEVICE;
    }
    *output = o.release();
    return MS_OK;
}

ms_status ms_output_create(ms_engine* engine, const char* uid, ms_output** output) {
    if (!engine || !output) return MS_ERR_INVALID_ARGUMENT;
    AudioObjectID device{};
    if (const ms_status status = resolveDevice(uid, device); status != MS_OK) return status;
    return createDevice(engine, device, output, false);
}
ms_status ms_output_set_apple_spatial(ms_output* o, ms_apple_spatial* stage) {
    if (!o) return MS_ERR_INVALID_ARGUMENT;
    if (o->configured) return MS_ERR_UNSUPPORTED; // Manual mixer belongs to legacy output, never automatic policy.
    if (o->running) return MS_ERR_INVALID_ARGUMENT;
    if (stage && o->converting) return MS_ERR_UNSUPPORTED;
    const std::uint32_t speakers = ms_engine_output_channels(o->engine);
    if (stage && speakers <= 2) return MS_ERR_INVALID_ARGUMENT;
    if (stage && o->appleChannels.size() != speakers) {
        o->appleMemory.assign(static_cast<std::size_t>(speakers) * o->maxFrames, 0.0f);
        o->appleChannels.clear();
        for (std::uint32_t c = 0; c < speakers; ++c) o->appleChannels.push_back(o->appleMemory.data() + static_cast<std::size_t>(c) * o->maxFrames);
    }
    o->apple = stage;
    if (stage) o->renderPlanes = {o->left.data(), o->right.data()};
    else if (o->subChannel < 0 && o->engineChannels > 2) o->renderPlanes = o->channels;
    return MS_OK;
}

ms_status ms_output_start(ms_output* o) {
    if (!o) return MS_ERR_INVALID_ARGUMENT;
    if (o->configured) {
        o->desiredRunning = true;
        return ms_output_service(o);
    }
    if (o->running) return MS_OK;
    o->wantLeave.store(false, std::memory_order_release);
    o->join.reset();
    for (AudioObjectPropertySelector selector : kWatched) {
        const AudioObjectPropertyAddress a = address(selector, selector == kAudioDevicePropertyStreamConfiguration ? kAudioObjectPropertyScopeOutput : kAudioObjectPropertyScopeGlobal);
        AudioObjectAddPropertyListener(o->device, &a, deviceListener, o);
    }
    o->listening = true;
    if (AudioDeviceStart(o->device, o->proc) != noErr) { ms_output_stop(o); return MS_ERR_DEVICE; }
    o->running = true;
    return MS_OK;
}

ms_status ms_output_stop(ms_output* o) {
    if (!o) return MS_ERR_INVALID_ARGUMENT;
    if (o->configured) { o->desiredRunning = false; return o->child ? ms_output_stop(o->child) : MS_OK; }
    if (o->running) {
        o->wantLeave.store(true, std::memory_order_release);
        for (int i = 0; i < 40 && o->joined.load(std::memory_order_acquire); ++i) usleep(5000);
        AudioDeviceStop(o->device, o->proc);
        o->running = false;
    }
    if (o->listening) {
        for (AudioObjectPropertySelector selector : kWatched) {
            const AudioObjectPropertyAddress a = address(selector, selector == kAudioDevicePropertyStreamConfiguration ? kAudioObjectPropertyScopeOutput : kAudioObjectPropertyScopeGlobal);
            AudioObjectRemovePropertyListener(o->device, &a, deviceListener, o);
        }
        o->listening = false;
    }
    return MS_OK;
}

void ms_output_destroy(ms_output* o) {
    if (!o) return;
    if (o->configured) { ms_output_destroy(o->child); delete o; return; }
    ms_output_stop(o);
    AudioDeviceDestroyIOProcID(o->device, o->proc);
    if (o->workgroup) os_release(o->workgroup);
    delete o;
}

void ms_output_get_stats(const ms_output* o, ms_output_stats* s) {
    if (!s) return;
    *s = ms_output_stats{};
    if (!o) return;
    if (o->configured) { if (o->child) ms_output_get_stats(o->child, s); return; }
    s->callbacks = o->callbacks.load(std::memory_order_relaxed);
    s->overruns = o->overruns.load(std::memory_order_relaxed);
    s->buffer_frames = o->bufferFrames.load(std::memory_order_relaxed);
    s->workgroup_joined = o->joinedOnce.load(std::memory_order_relaxed);
    s->device_alive = o->alive.load(std::memory_order_relaxed);
    s->latency_frames = o->latency.load(std::memory_order_relaxed);
    s->device_channels = o->deviceChannels;
    s->engine_channels = o->engineChannels;
    s->sub_channel = o->subChannel;
}


void ms_output_config_init(ms_output_config* config) {
    if (config) *config = {nullptr, MS_OUTPUT_AUTOMATIC, 1};
}
static ms_status classifyDevice(AudioObjectID device, ms_output_device_info* info) {
    Float64 rate{}; UInt32 transport{}, source{};
    if (getProperty(device, kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal, rate) != noErr) return MS_ERR_DEVICE;
    info->sample_rate = float(rate); info->channels = outputChannels(device);
    getProperty(device, kAudioDevicePropertyTransportType, kAudioObjectPropertyScopeGlobal, transport);
    switch (transport) {
    case kAudioDeviceTransportTypeBuiltIn: info->transport = MS_TRANSPORT_BUILT_IN; break;
    case kAudioDeviceTransportTypeUSB: info->transport = MS_TRANSPORT_USB; break;
    case kAudioDeviceTransportTypeBluetooth: case kAudioDeviceTransportTypeBluetoothLE: info->transport = MS_TRANSPORT_BLUETOOTH; break;
    case kAudioDeviceTransportTypeAirPlay: info->transport = MS_TRANSPORT_AIRPLAY; break;
    case kAudioDeviceTransportTypeHDMI: case kAudioDeviceTransportTypeDisplayPort: info->transport = MS_TRANSPORT_HDMI; break;
    default: info->transport = transport ? MS_TRANSPORT_OTHER : MS_TRANSPORT_UNKNOWN; break;
    }
    // HAL data-source identifiers document internal speaker/headphone routes; never infer capabilities from product names.
    getProperty(device, kAudioDevicePropertyDataSource, kAudioObjectPropertyScopeOutput, source);
    UInt32 l{}, r{}, sub{};
    const char* reason = "Device does not identify its acoustic role; select a profile explicitly.";
    if (source == 'hdpn') { info->classification = MS_DEVICE_HEADPHONES; reason = "HAL reports headphone data source."; }
    else if (info->transport == MS_TRANSPORT_BUILT_IN && source == 'ispk') {
        info->classification = MS_DEVICE_BUILT_IN_SPEAKERS; reason = "HAL reports built-in internal-speaker data source.";
    } else if (stereoSub(device, info->channels, l, r, sub)) {
        info->classification = MS_DEVICE_TRUE_2_1; reason = "HAL channel layout provides left, right and a sub channel (or exactly three unlabelled channels).";
    } else if (info->channels == 2) {
        info->classification = MS_DEVICE_STEREO; reason = "Two output channels; headphones, desk speakers and downstream subwoofer cannot be distinguished.";
    } else if (info->channels > 2) { info->classification = MS_DEVICE_MULTICHANNEL; reason = "HAL reports multiple output channels; speaker positions require its layout."; }
    info->degraded_bluetooth = info->transport == MS_TRANSPORT_BLUETOOTH && (info->channels == 1 || rate <= 24000);
    std::snprintf(info->reason, sizeof info->reason, "%s", reason);
    return info->channels ? MS_OK : MS_ERR_DEVICE;
}
ms_status ms_output_classify_device(const char* uid, ms_output_device_info* info) {
    if (!info) return MS_ERR_INVALID_ARGUMENT;
    *info = {};
    AudioObjectID device{};
    auto status = resolveDevice(uid, device);
    if (status != MS_OK) return status;
    return classifyDevice(device, info);
}
ms_status ms_output_create_configured(ms_engine* engine, const ms_output_config* config, ms_output** output) {
    if (!engine || !output) return MS_ERR_INVALID_ARGUMENT;
    *output = nullptr;
    ms_output_config defaults{}; ms_output_config_init(&defaults);
    const auto& c = config ? *config : defaults;
    if (c.policy < MS_OUTPUT_AUTOMATIC || c.policy > MS_OUTPUT_FORCE_PHASE || c.allow_sample_rate_conversion > 1) return MS_ERR_INVALID_ARGUMENT;
    if (c.policy == MS_OUTPUT_FORCE_PHASE) return MS_ERR_UNSUPPORTED;
    auto o = std::make_unique<ms_output>();
    o->configured = true; o->engine = engine; o->followsDefault = c.device_uid == nullptr;
    if (c.device_uid) o->pinnedUID = c.device_uid;
    o->allowConversion = c.allow_sample_rate_conversion != 0;
    o->route.active_policy = MS_OUTPUT_FORCE_NATIVE;
    o->route.engine_sample_rate = ms_engine_sample_rate(engine);
    // A missing pinned device is recoverable, and creation must not start audio.
    const auto status = ms_output_service(o.get());
    if (status != MS_OK && status != MS_ERR_DEVICE && status != MS_ERR_NOT_FOUND) return status;
    *output = o.release(); return MS_OK;
}
ms_status ms_output_service(ms_output* o) {
    if (!o || !o->configured) return MS_ERR_INVALID_ARGUMENT;
    o->route.events = 0;
    const char* uid = o->followsDefault ? nullptr : o->pinnedUID.c_str();
    AudioObjectID device{};
    ms_output_device_info info{};
    auto status = resolveDevice(uid, device);
    if (status == MS_OK) status = classifyDevice(device, &info);
    UInt32 alive = 0;
    if (status == MS_OK && (getProperty(device, kAudioDevicePropertyDeviceIsAlive, kAudioObjectPropertyScopeGlobal, alive) != noErr || !alive)) status = MS_ERR_DEVICE;

    if (status != MS_OK) {
        if (o->child) { ms_output_destroy(o->child); o->child = nullptr; }
        mspatial::core::routeLost(o->route);
        std::snprintf(o->route.reason, sizeof o->route.reason, "Output unavailable; retrying %s on service calls.", o->followsDefault ? "system default" : "the pinned UID");
        return status;
    }
    const bool changed = !o->child || o->child->device != device || float(o->child->sampleRate) != info.sample_rate ||
                         o->child->deviceChannels != info.channels || o->child->rateChanged.load() || !o->child->alive.load();
    if (changed) {
        if (o->child && o->child->running && o->child->alive.load() && !o->child->rateChanged.load()) {
            o->child->fadeOut.store(true, std::memory_order_release);
            // Bounded control-thread wait; do not require a callback from disconnected hardware.
            for (unsigned wait = 0; wait < 50 && !o->child->fadedOut.load(std::memory_order_acquire); ++wait) usleep(1000);
        }
        ms_output_destroy(o->child); o->child = nullptr;
        // Classify, bind and query latency on one HAL device even if the default changes mid-call.
        status = createDevice(o->engine, device, &o->child, o->allowConversion);
        if (status == MS_OK && (float(o->child->sampleRate) != info.sample_rate || o->child->deviceChannels != info.channels)) {
            ms_output_destroy(o->child); o->child = nullptr;
            status = MS_ERR_DEVICE;
        }
        if (status != MS_OK) {
            mspatial::core::routeLost(o->route);
            std::snprintf(o->route.reason, sizeof o->route.reason, "Native route rebuild failed (%d). Service will retry.", int(status));
            return status;
        }
        o->child->fadeFrames = unsigned(info.sample_rate * .01);
    }
    // A prepared but stopped child also comes through here on the initial start and on resume.
    if (o->desiredRunning && !o->child->running && (status = ms_output_start(o->child)) != MS_OK) {
        ms_output_destroy(o->child); o->child = nullptr;
        mspatial::core::routeLost(o->route);
        std::snprintf(o->route.reason, sizeof o->route.reason, "Native playback start failed (%d). Service will retry.", int(status));
        return status;
    }
    mspatial::core::routeReady(o->route, info, changed);
    // Latency may change independently of rate (wireless buffering, stream changes).
    UInt32 deviceLatency = 0, safety = 0;
    getProperty(device, kAudioDevicePropertyLatency, kAudioObjectPropertyScopeOutput, deviceLatency);
    getProperty(device, kAudioDevicePropertySafetyOffset, kAudioObjectPropertyScopeOutput, safety);
    const auto streamsAddress = address(kAudioDevicePropertyStreams, kAudioObjectPropertyScopeOutput);
    UInt32 bytes = 0, streamLatency = 0;
    if (AudioObjectGetPropertyDataSize(device, &streamsAddress, 0, nullptr, &bytes) == noErr) {
        std::vector<AudioStreamID> streams(bytes / sizeof(AudioStreamID));
        if (!streams.empty() && AudioObjectGetPropertyData(device, &streamsAddress, 0, nullptr, &bytes, streams.data()) == noErr)
            for (auto stream : streams) { UInt32 latency = 0; getProperty(stream, kAudioStreamPropertyLatency, kAudioObjectPropertyScopeGlobal, latency); streamLatency = std::max(streamLatency, latency); }
    }
    o->child->latency.store(deviceLatency + safety + streamLatency);
    o->route.converting = o->child->converting;
    o->route.device_latency_frames = o->child->latency.load();
    o->route.converter_latency_frames = o->child->converting ? o->child->converter.delayInputFrames() : 0;
    o->route.total_latency_seconds = o->route.device_latency_frames / double(info.sample_rate) +
                                    o->route.converter_latency_frames / double(o->route.engine_sample_rate);
    std::snprintf(o->route.reason, sizeof o->route.reason, "%s", info.degraded_bluetooth ?
        "Native spatialization; degraded Bluetooth mono/low-rate route observed (possible call profile)." :
        "Native spatialization; PHASE capability and personalized/head-tracking ownership are not verified.");
    return MS_OK;
}
void ms_output_get_route_info(const ms_output* o, ms_output_route_info* info) {
    if (!info) return;
    *info = o && o->configured ? o->route : ms_output_route_info{};
}

}  // extern "C"
