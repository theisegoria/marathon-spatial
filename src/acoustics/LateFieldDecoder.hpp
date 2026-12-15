#pragma once
#include "acoustics/Convolver.hpp"
#include "marathon_spatial/marathon_spatial.h"
#include <array>
namespace mspatial::acoustics {
// Control-side design, allocation-free rendering. Dedicated diffuse FOA tail
// decoder; not a replacement for directional source decoding.
class LateFieldDecoder {
  public:
    bool prepare(const ms_hrtf *hrtf, float sampleRate);
    void process(float *const *foa, float *left, float *right, unsigned frames);
    static constexpr unsigned chunk = 512;

  private:
    std::array<PartitionedConvolver, 4> filters_;
    std::array<std::array<float, chunk>, 2> scratch_{};
};
} // namespace mspatial::acoustics
