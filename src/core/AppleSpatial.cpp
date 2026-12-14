// SPDX-License-Identifier: Apache-2.0
// Apple's AUSpatialMixer as the final binaural stage for a speaker bed. See marathon_spatial_output.h.
#include <AudioToolbox/AudioToolbox.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <new>
#include <vector>

#include "marathon_spatial/marathon_spatial_apple.h"

struct ms_apple_spatial {
    AudioUnit mixer{};
    std::uint32_t channels{}, maxFrames{};
    const float* const* input{};
    std::vector<float> silence;
    Float64 sampleTime{};
    AudioBufferList* output{};
};

namespace {

OSStatus pull(void* user, AudioUnitRenderActionFlags*, const AudioTimeStamp*, UInt32, UInt32 frames, AudioBufferList* data) {
    auto& s = *static_cast<ms_apple_spatial*>(user);
    for (UInt32 c = 0; c < data->mNumberBuffers; ++c) {
        float* out = static_cast<float*>(data->mBuffers[c].mData);
        const float* in = s.input && c < s.channels ? s.input[c] : nullptr;
        if (in) std::memcpy(out, in, frames * sizeof(float));
        else std::memset(out, 0, frames * sizeof(float));
    }
    return noErr;
}

AudioStreamBasicDescription floatFormat(Float64 rate, UInt32 channels) {
    AudioStreamBasicDescription f{};
    f.mSampleRate = rate;
    f.mFormatID = kAudioFormatLinearPCM;
    f.mFormatFlags = static_cast<AudioFormatFlags>(kAudioFormatFlagsNativeFloatPacked) | static_cast<AudioFormatFlags>(kAudioFormatFlagIsNonInterleaved);
    f.mBytesPerPacket = f.mBytesPerFrame = sizeof(float);
    f.mFramesPerPacket = 1;
    f.mChannelsPerFrame = channels;
    f.mBitsPerChannel = 32;
    return f;
}

}  // namespace

extern "C" {

ms_status ms_apple_spatial_create(float rate, const ms_speaker_layout* bed, uint32_t maxFrames, int headTracking, ms_apple_spatial** stage) {
    if (!stage || !bed || bed->count == 0 || bed->count > MS_MAX_SPEAKERS || !(rate >= 8000.0f) || maxFrames == 0 || maxFrames > 8192)
        return MS_ERR_INVALID_ARGUMENT;
    *stage = nullptr;
    AudioComponentDescription d{kAudioUnitType_Mixer, kAudioUnitSubType_SpatialMixer, kAudioUnitManufacturer_Apple, 0, 0};
    AudioComponent component = AudioComponentFindNext(nullptr, &d);
    if (!component) return MS_ERR_UNSUPPORTED;
    auto* s = new (std::nothrow) ms_apple_spatial;
    if (!s) return MS_ERR_OUT_OF_MEMORY;
    s->channels = bed->count;
    s->maxFrames = maxFrames;
    const auto fail = [&](ms_status status) {
        ms_apple_spatial_destroy(s);
        return status;
    };
    if (AudioComponentInstanceNew(component, &s->mixer) != noErr) return fail(MS_ERR_UNSUPPORTED);
    UInt32 one = 1;
    AudioUnitSetProperty(s->mixer, kAudioUnitProperty_ElementCount, kAudioUnitScope_Input, 0, &one, sizeof one);
    const AudioStreamBasicDescription in = floatFormat(rate, bed->count), out = floatFormat(rate, 2);
    if (AudioUnitSetProperty(s->mixer, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &in, sizeof in) != noErr ||
        AudioUnitSetProperty(s->mixer, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Output, 0, &out, sizeof out) != noErr)
        return fail(MS_ERR_UNSUPPORTED);
    // The bed by direction: each channel at its speaker's azimuth and elevation. Ours turns left for a positive azimuth; Core Audio's
    // spherical coordinates turn right, so the sign flips.
    const std::size_t size = offsetof(AudioChannelLayout, mChannelDescriptions) + bed->count * sizeof(AudioChannelDescription);
    auto* layout = static_cast<AudioChannelLayout*>(std::calloc(1, size));
    if (!layout) return fail(MS_ERR_OUT_OF_MEMORY);
    layout->mChannelLayoutTag = kAudioChannelLayoutTag_UseChannelDescriptions;
    layout->mNumberChannelDescriptions = bed->count;
    for (UInt32 c = 0; c < bed->count; ++c) {
        AudioChannelDescription& cd = layout->mChannelDescriptions[c];
        if (bed->speakers[c].lfe) {
            cd.mChannelLabel = kAudioChannelLabel_LFEScreen;
            continue;
        }
        cd.mChannelLabel = kAudioChannelLabel_UseCoordinates;
        cd.mChannelFlags = kAudioChannelFlags_SphericalCoordinates;
        cd.mCoordinates[kAudioChannelCoordinates_Azimuth] = -bed->speakers[c].azimuth_degrees;
        cd.mCoordinates[kAudioChannelCoordinates_Elevation] = bed->speakers[c].elevation_degrees;
        cd.mCoordinates[kAudioChannelCoordinates_Distance] = 1.0f;
    }
    const OSStatus layoutStatus = AudioUnitSetProperty(s->mixer, kAudioUnitProperty_AudioChannelLayout, kAudioUnitScope_Input, 0, layout, UInt32(size));
    std::free(layout);
    if (layoutStatus != noErr) return fail(MS_ERR_UNSUPPORTED);
    // Scopes as AudioUnitProperties.h gives them: algorithm and source mode per input, the rest global. The mixer's own default output
    // type is external speakers and would be wrong on headphones, so a refusal of the first three is a failure. Its reverb is off by
    // default and set off again, because the engine has already rendered the room: a second reverb would be a second room.
    UInt32 algorithm = kSpatializationAlgorithm_UseOutputType, mode = kSpatialMixerSourceMode_AmbienceBed,
           outputType = kSpatialMixerOutputType_Headphones, tracking = headTracking ? 1 : 0, personal = kSpatialMixerPersonalizedHRTFMode_Auto,
           reverb = 0;
    if (AudioUnitSetProperty(s->mixer, kAudioUnitProperty_SpatializationAlgorithm, kAudioUnitScope_Input, 0, &algorithm, sizeof algorithm) != noErr ||
        AudioUnitSetProperty(s->mixer, kAudioUnitProperty_SpatialMixerSourceMode, kAudioUnitScope_Input, 0, &mode, sizeof mode) != noErr ||
        AudioUnitSetProperty(s->mixer, kAudioUnitProperty_SpatialMixerOutputType, kAudioUnitScope_Global, 0, &outputType, sizeof outputType) != noErr)
        return fail(MS_ERR_UNSUPPORTED);
    AudioUnitSetProperty(s->mixer, kAudioUnitProperty_UsesInternalReverb, kAudioUnitScope_Global, 0, &reverb, sizeof reverb);
    AudioUnitSetProperty(s->mixer, kAudioUnitProperty_SpatialMixerEnableHeadTracking, kAudioUnitScope_Global, 0, &tracking, sizeof tracking);
    AudioUnitSetProperty(s->mixer, kAudioUnitProperty_SpatialMixerPersonalizedHRTFMode, kAudioUnitScope_Global, 0, &personal, sizeof personal);
    UInt32 frames = maxFrames;
    AudioUnitSetProperty(s->mixer, kAudioUnitProperty_MaximumFramesPerSlice, kAudioUnitScope_Global, 0, &frames, sizeof frames);
    AURenderCallbackStruct callback{pull, s};
    if (AudioUnitSetProperty(s->mixer, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0, &callback, sizeof callback) != noErr)
        return fail(MS_ERR_UNSUPPORTED);
    if (AudioUnitInitialize(s->mixer) != noErr) return fail(MS_ERR_UNSUPPORTED);
    s->output = static_cast<AudioBufferList*>(std::calloc(1, offsetof(AudioBufferList, mBuffers) + 2 * sizeof(AudioBuffer)));
    if (!s->output) return fail(MS_ERR_OUT_OF_MEMORY);
    s->output->mNumberBuffers = 2;
    *stage = s;
    return MS_OK;
}

void ms_apple_spatial_destroy(ms_apple_spatial* s) {
    if (!s) return;
    if (s->mixer) {
        AudioUnitUninitialize(s->mixer);
        AudioComponentInstanceDispose(s->mixer);
    }
    std::free(s->output);
    delete s;
}

ms_status ms_apple_spatial_process(ms_apple_spatial* s, const float* const* channels, uint32_t frames, float* left, float* right) {
    if (!s || !channels || !left || !right || frames == 0) return MS_ERR_INVALID_ARGUMENT;
    if (frames > s->maxFrames) return MS_ERR_LIMIT_REACHED;
    s->input = channels;
    float* outs[2] = {left, right};
    for (int c = 0; c < 2; ++c) {
        s->output->mBuffers[c].mNumberChannels = 1;
        s->output->mBuffers[c].mDataByteSize = frames * sizeof(float);
        s->output->mBuffers[c].mData = outs[c];
    }
    AudioTimeStamp stamp{};
    stamp.mFlags = kAudioTimeStampSampleTimeValid;
    stamp.mSampleTime = s->sampleTime;
    AudioUnitRenderActionFlags flags = 0;
    const OSStatus status = AudioUnitRender(s->mixer, &flags, &stamp, 0, frames, s->output);
    s->sampleTime += frames;
    s->input = nullptr;
    return status == noErr ? MS_OK : MS_ERR_DEVICE;
}

ms_status ms_apple_spatial_get_state(const ms_apple_spatial* s, ms_apple_spatial_state* state) {
    if (!s || !s->mixer || !state) return MS_ERR_INVALID_ARGUMENT;
    *state = {};
    const auto read = [&](AudioUnitPropertyID id, AudioUnitScope scope) {
        UInt32 value = 0, size = sizeof value;
        return AudioUnitGetProperty(s->mixer, id, scope, 0, &value, &size) == noErr ? value : 0xffffffffu;
    };
    state->headphones = read(kAudioUnitProperty_SpatialMixerOutputType, kAudioUnitScope_Global) == kSpatialMixerOutputType_Headphones;
    state->use_output_type = read(kAudioUnitProperty_SpatializationAlgorithm, kAudioUnitScope_Input) == kSpatializationAlgorithm_UseOutputType;
    state->ambience_bed = read(kAudioUnitProperty_SpatialMixerSourceMode, kAudioUnitScope_Input) == kSpatialMixerSourceMode_AmbienceBed;
    state->internal_reverb = read(kAudioUnitProperty_UsesInternalReverb, kAudioUnitScope_Global) == 1u;
    state->head_tracking = read(kAudioUnitProperty_SpatialMixerEnableHeadTracking, kAudioUnitScope_Global) == 1u;
    state->personalized_mode = read(kAudioUnitProperty_SpatialMixerPersonalizedHRTFMode, kAudioUnitScope_Global);
    state->personalized_in_use = uint32_t(ms_apple_spatial_personalized(s));
    bool zero = true;
    for (const AudioUnitParameterID id : {kSpatialMixerParam_HeadYaw, kSpatialMixerParam_HeadPitch, kSpatialMixerParam_HeadRoll}) {
        AudioUnitParameterValue v = 0;
        if (AudioUnitGetParameter(s->mixer, id, kAudioUnitScope_Global, 0, &v) == noErr && v != 0.0f) zero = false;
    }
    state->head_rotation_zero = zero;
    Float64 latency = 0;
    UInt32 latencySize = sizeof latency;
    if (AudioUnitGetProperty(s->mixer, kAudioUnitProperty_Latency, kAudioUnitScope_Global, 0, &latency, &latencySize) == noErr && latency > 0 &&
        latency < 1)
        state->latency_seconds = float(latency);
    return MS_OK;
}

int ms_apple_spatial_personalized(const ms_apple_spatial* s) {
    if (!s || !s->mixer) return 0;
    UInt32 value = 0, size = sizeof value;
    return AudioUnitGetProperty(s->mixer, kAudioUnitProperty_SpatialMixerAnyInputIsUsingPersonalizedHRTF, kAudioUnitScope_Global, 0, &value, &size) == noErr &&
           value != 0;
}

}  // extern "C"
