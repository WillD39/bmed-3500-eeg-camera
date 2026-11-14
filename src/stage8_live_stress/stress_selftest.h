// stress_selftest.h
// =============================================================================
// STAGE 8 - the "selftest" command: runs the board's own stress math on the
// 4-s test section in include/stress_model_testvector.h and compares every
// step with the numbers the Python analysis got for the same section:
//   filtered samples, RMS, peak-to-peak, 60 Hz, quality, the 6 relative band
//   powers, the 6 features and the probability.
// PASS = every feature within FEATURE_TOLERANCE and the probability within
// PROBABILITY_TOLERANCE (both 0.001) of Python's, and the same quality result.
//
// No Arduino functions, so the laptop test can run the very same check.
// =============================================================================
#pragma once

#include <string.h>

#include "stress_dsp.h"
#include "stress_model_testvector.h"

namespace stress {

namespace TV = stress_testvector;

struct SelftestResult {
  bool pass;
  bool sameModel;            // the test vector was made with the model in stress_model.h
  int quality;               // ours (Python: TV::EXPECTED_QUALITY)
  double maxFilteredDiff;    // µV, at the check points
  double maxStatsDiff;       // µV: RMS, peak-to-peak and 60 Hz
  double maxRelativeDiff;    // relative band powers
  double maxFeatureDiff;     // the 6 features
  double probability;        // ours
  double probabilityDiff;    // ours - Python's (absolute)
  double features[stress_dsp::FEATURES];
};

inline double biggerOf(double a, double b) { return a > b ? a : b; }

// 'analyzer' must not be used by another task at the same time.
inline SelftestResult runSelftest(stress_dsp::SectionAnalyzer &analyzer) {
  using namespace stress_dsp;
  SelftestResult r = {};
  r.sameModel = strcmp(TV::MODEL_VERSION, M::MODEL_VERSION) == 0;
  SectionResult section;
  section.quality = 0;
  for (int ch = 0; ch < CHANNELS; ch++) {
    ChannelResult &c = section.channel[ch];
    analyzer.processChannel(TV::RAW_MV[ch], TV::UV_PER_MV, c);  // same code as the live detector
    section.quality |= c.quality;
    for (int i = 0; i < TV::NUM_FILTER_CHECKS; i++) {
      double diff = fabs(analyzer.filtered[TV::FILTER_CHECK_INDEX[i]] - TV::EXPECTED_FILTERED_UV[ch][i]);
      r.maxFilteredDiff = biggerOf(r.maxFilteredDiff, diff);
    }
    r.maxStatsDiff = biggerOf(r.maxStatsDiff, fabs(c.rmsUv - TV::EXPECTED_RMS_UV[ch]));
    r.maxStatsDiff = biggerOf(r.maxStatsDiff, fabs(c.peakToPeakUv - TV::EXPECTED_PEAK_TO_PEAK_UV[ch]));
    r.maxStatsDiff = biggerOf(r.maxStatsDiff, fabs(c.lineNoiseUv - TV::EXPECTED_LINE_NOISE_UV[ch]));
    for (int b = 0; b < BANDS; b++) {
      section.relative[ch * BANDS + b] = c.relative[b];
    }
  }
  r.quality = section.quality;
  for (int i = 0; i < FEATURES; i++) {
    r.maxRelativeDiff = biggerOf(r.maxRelativeDiff, fabs(section.relative[i] - TV::EXPECTED_RELATIVE_POWER[i]));
  }
  normalize(section.relative, TV::BASELINE_MEDIANS, r.features);
  for (int i = 0; i < FEATURES; i++) {
    r.maxFeatureDiff = biggerOf(r.maxFeatureDiff, fabs(r.features[i] - TV::EXPECTED_FEATURES[i]));
  }
  r.probability = probability(r.features);
  r.probabilityDiff = fabs(r.probability - TV::EXPECTED_PROBABILITY);
  // (isnan checks: a NaN would make every "<" comparison false anyway, so it FAILS)
  r.pass = r.quality == TV::EXPECTED_QUALITY && r.maxFeatureDiff <= TV::FEATURE_TOLERANCE &&
           r.probabilityDiff <= TV::PROBABILITY_TOLERANCE && r.maxFilteredDiff <= TV::FILTERED_TOLERANCE_UV;
  return r;
}

}  // namespace stress
