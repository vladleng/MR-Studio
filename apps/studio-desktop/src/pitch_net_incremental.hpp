#pragma once
// Monophonic pitch-only adaptation of SessionLoops/PitchNet
// bf41c3b81a2b7abd74813a0638db26d22682ac6c, IncrementalSynthesizer.cpp
// and BreathSibilanceProtection.h. Upstream license is distributed with
// PitchNet; see cmake/PitchNet.cmake. Keep these algorithms tied to that pin.
// Project state, publication and cache ownership remain in MR Studio.
#include <Audio/BreathSibilanceDetector.h>
#include <Audio/Synthesis/CommitPhaseAlign.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <utility>
#include <vector>

namespace mrs::desktop::pitch_incremental {
using breathsibilance::isNoise;
using breathsibilance::labelAt;

inline void protectNoiseInBlendMask(std::vector<float> &mask,
                                    const std::vector<std::uint8_t> &labels,
                                    int startFrame, int numFrames, int hopSize,
                                    int fadeSamples = 256)
{
  if (labels.empty() || numFrames <= 0 || hopSize <= 0)
    return;

  const int numSamples = static_cast<int>(mask.size());
  const int halfHop = hopSize / 2;
  int frame = 0;
  while (frame < numFrames)
  {
    if (!isNoise(labelAt(labels, startFrame + frame)))
    {
      ++frame;
      continue;
    }
    const int runStart = frame;
    while (frame < numFrames && isNoise(labelAt(labels, startFrame + frame)))
      ++frame;
    const int runEnd = frame;

    const bool fadeIn = runStart > 0;
    const bool fadeOut = runEnd < numFrames;
    const int first =
        fadeIn ? std::clamp(runStart * hopSize - halfHop, 0, numSamples) : 0;
    const int last =
        fadeOut ? std::clamp(runEnd * hopSize - halfHop, 0, numSamples)
                : numSamples;
    const int length = last - first;
    if (length <= 0)
      continue;

    const int fade = std::min(fadeSamples, length / 4);
    for (int sample = first; sample < last; ++sample)
    {
      float keepOriginal = 1.0f;
      if (fadeIn && fade > 0 && sample < first + fade)
        keepOriginal = static_cast<float>(sample - first + 1) /
                       static_cast<float>(fade + 1);
      if (fadeOut && fade > 0 && sample >= last - fade)
        keepOriginal =
            std::min(keepOriginal, static_cast<float>(last - sample) /
                                       static_cast<float>(fade + 1));
      mask[static_cast<size_t>(sample)] *= 1.0f - keepOriginal;
    }
  }
}

inline int findBestCommitSpliceCenter(const float *existing,
                              const std::vector<float> &rendered,
                              int nominalCenter, int searchRadius,
                              int fadeHalf) {
  const int sampleCount = static_cast<int>(rendered.size());
  // A truncated nominal fade cannot be compared fairly with a full candidate.
  if (existing == nullptr || fadeHalf <= 0 || searchRadius <= 0 ||
      nominalCenter < fadeHalf || nominalCenter > sampleCount - fadeHalf)
    return nominalCenter;

  auto scoreAt = [&](int center) {
    double error = 0.0;
    double energy = 0.0;
    for (int offset = -fadeHalf; offset < fadeHalf; ++offset) {
      const double t = static_cast<double>(offset + fadeHalf) / (2 * fadeHalf);
      const double blend = t * t * (3.0 - 2.0 * t);
      // Emphasize where both signals contribute, for either fade direction.
      const double weight = 4.0 * blend * (1.0 - blend);
      const double oldValue = existing[center + offset];
      const double newValue = rendered[static_cast<size_t>(center + offset)];
      const double difference = oldValue - newValue;
      error += weight * difference * difference;
      energy += weight * (oldValue * oldValue + newValue * newValue);
    }
    // Stabilize near-silent windows instead of chasing tiny numerical changes.
    return error / (energy + 2 * fadeHalf * 1.0e-10);
  };

  const double nominalScore = scoreAt(nominalCenter);
  double bestScore = nominalScore;
  int bestCenter = nominalCenter;
  const int radius = std::min(searchRadius, fadeHalf);
  // Visit nearest candidates first so equal scores prefer less displacement.
  for (int distance = 1; distance <= radius; ++distance) {
    for (int direction : {-1, 1}) {
      const int center = nominalCenter + direction * distance;
      if (center < fadeHalf || center > sampleCount - fadeHalf)
        continue;
      const double score = scoreAt(center);
      if (score < bestScore) {
        bestScore = score;
        bestCenter = center;
      }
    }
  }
  // Require both a 10% relative and 0.01 absolute normalized improvement.
  return nominalScore - bestScore > std::max(0.01, nominalScore * 0.10)
             ? bestCenter
             : nominalCenter;
}

inline std::pair<int,int> synthesis_range(const std::vector<std::uint8_t>& voicedMask,
                                         int dirtyStart,int dirtyEnd) {
  const int totalFrames=static_cast<int>(voicedMask.size());
  dirtyStart=std::clamp(dirtyStart,0,totalFrames);
  dirtyEnd=std::clamp(dirtyEnd,dirtyStart,totalFrames);
  // Give the vocoder enough temporal context to stabilize local phase when
  // doing chunked re-synthesis.
  constexpr int kPadFrames = 24;
  // Bridge short UV gaps so adjacent notes around consonants are synthesized
  // together; this avoids junction phase resets between neighboring notes.
  constexpr int kGapBridgeFrames = 16;

  auto isVoiced = [&](int idx) -> bool {
    return idx >= 0 && idx < totalFrames && static_cast<bool>(voicedMask[idx]);
  };

  // Expand backward to include neighboring voiced segments across short gaps.
  int start = dirtyStart;
  int backGap = 0;
  while (start > 0) {
    if (isVoiced(start - 1)) {
      --start;
      backGap = 0;
      continue;
    }
    if (backGap < kGapBridgeFrames) {
      --start;
      ++backGap;
      continue;
    }
    break;
  }
  start = std::max(0, start - kPadFrames);

  // Expand forward to include neighboring voiced segments across short gaps.
  int end = dirtyEnd;
  int fwdGap = 0;
  while (end < totalFrames) {
    if (isVoiced(end)) {
      ++end;
      fwdGap = 0;
      continue;
    }
    if (fwdGap < kGapBridgeFrames) {
      ++end;
      ++fwdGap;
      continue;
    }
    break;
  }
  end = std::min(totalFrames, end + kPadFrames);

  return {start, end};
}

inline std::vector<float> blend_mask(const std::vector<std::uint8_t>& voicedMask,
                                     const std::vector<std::uint8_t>& labels,
                                     int startFrame,int endFrame,int hopSize,
                                     int noiseFadeSamples) {
  const int totalFrames=static_cast<int>(voicedMask.size());
  const int numFrames = endFrame - startFrame;
  const int numSamples = numFrames * hopSize;

  // Step 1: stability-first frame mask.
  // Default to synthesized audio in the whole region to avoid internal
  // orig/synth combing artifacts at note junctions.
  std::vector<float> frameMask(numFrames, 1.0f);

  // Keep original audio only for long unvoiced runs (e.g. clear breaths/silence),
  // not for short UV gaps between notes.
  constexpr int kKeepOriginalUnvoicedFrames = 24;
  if (numFrames > 0 && totalFrames > 0) {
    int i = 0;
    while (i < numFrames) {
      const int gf = startFrame + i;
      const bool voiced =
          gf >= 0 && gf < totalFrames && static_cast<bool>(voicedMask[gf]);
      if (voiced) {
        ++i;
        continue;
      }

      const int runStart = i;
      while (i < numFrames) {
        const int g = startFrame + i;
        const bool v =
            g >= 0 && g < totalFrames && static_cast<bool>(voicedMask[g]);
        if (v)
          break;
        ++i;
      }
      const int runEnd = i;
      const int runLen = runEnd - runStart;
      if (runLen >= kKeepOriginalUnvoicedFrames) {
        for (int k = runStart; k < runEnd; ++k)
          frameMask[k] = 0.0f;
      }
    }
  }

  // Step 2: expand to per-sample (sample-and-hold)
  std::vector<float> mask(numSamples, 0.0f);
  for (int i = 0; i < numFrames; ++i) {
    int ss = i * hopSize;
    int se = std::min(ss + hopSize, numSamples);
    for (int s = ss; s < se; ++s)
      mask[s] = frameMask[i];
  }

  // Step 3: smooth transitions with a linear ramp at frame boundaries.
  // The ramp lies entirely inside the kept unvoiced run, never in the voiced
  // frames beside it: there it would mix the original voice with the
  // shifted one, which combs (the same rule as BreathSibilanceProtection.h).
  // A kept run is at least kKeepOriginalUnvoicedFrames long, so it has room.
  constexpr int kMinRampSamples = 512;
  const int kRampSamples = std::max(kMinRampSamples, hopSize * 2);
  for (int i = 0; i < numFrames - 1; ++i) {
    if (frameMask[i] == frameMask[i + 1])
      continue;
    // Transition at frame boundary
    const int center = (i + 1) * hopSize;
    // Synthesized -> original: the run starts here, ramp after the boundary.
    // Original -> synthesized: the run ends here, ramp before it.
    const bool intoOriginal = frameMask[i + 1] < frameMask[i];
    int rampStart = intoOriginal ? center : center - kRampSamples;
    int rampEnd = intoOriginal ? center + kRampSamples : center;
    rampStart = std::clamp(rampStart, 0, numSamples);
    rampEnd = std::clamp(rampEnd, 0, numSamples);
    if (rampEnd <= rampStart)
      continue;
    float fromVal = frameMask[i];
    float toVal = frameMask[i + 1];
    for (int s = rampStart; s < rampEnd; ++s) {
      float t = static_cast<float>(s - rampStart) /
                static_cast<float>(rampEnd - rampStart);
      mask[s] = fromVal + (toVal - fromVal) * t;
    }
  }
  protectNoiseInBlendMask(mask, labels, startFrame, numFrames, hopSize, noiseFadeSamples);
  return mask;
}
} // namespace mrs::desktop::pitch_incremental
