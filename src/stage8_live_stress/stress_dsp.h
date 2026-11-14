// stress_dsp.h
// =============================================================================
// STAGE 8 - the stress math for ONE 4-s section of EEG.
//
// This is a line-by-line copy of python/analysis/signal_processing.py, so the
// board gets the same numbers as the Python analysis. Every number it uses
// (filter coefficients, window sizes, band bins, rejection limits, the model)
// comes from include/stress_model.h, which the Python analysis writes.
//
// For each channel of a section (1000 samples, oldest first):
//   1. clipping: count raw readings <= CLIP_LOW_MV or >= CLIP_HIGH_MV
//   2. ADC mV -> µV at the electrodes, then subtract the section's mean
//   3. 60 Hz hum: the size of one DFT bin at exactly 60 Hz (before filtering)
//   4. filter: the 5 biquads of FILTER_SOS, in double, started "settled" at
//      the first value (as if it had been there forever: no start-up jump)
//   5. RMS and peak-to-peak of the filtered signal (flat line / too big)
//   6. Welch: three 2-s pieces (0-2, 1-3, 2-4 s), each minus its own mean,
//      times a Hann window, DFT, |X|^2 averaged over the 3 pieces
//   7. relative band power = sum of the band's bins / sum of the 1-40 Hz bins
// Then, for the section: features = log(relative / baseline median), and the
// model: z = (feature - mean) / std, score = intercept + sum(coef x z),
// probability = 1 / (1 + e^-score).
//
// It uses no Arduino functions, so the same file can also be compiled on a
// laptop and checked against Python (python -m analysis.check_firmware).
// =============================================================================
#pragma once

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "stress_model.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

namespace stress_dsp {

namespace M = stress_model;

constexpr int SECTION = M::SECTION_SAMPLES;      // 1000 samples = 4 s
constexpr int WINDOW = M::WELCH_WINDOW_SAMPLES;  // 500 samples = 2 s
constexpr int CHANNELS = M::NUM_CHANNELS;        // 2 (Fp1, Fp2)
constexpr int BANDS = M::NUM_BANDS;              // 3 (theta, alpha, beta)
constexpr int FEATURES = M::NUM_FEATURES;        // 6

static_assert(FEATURES == CHANNELS * BANDS, "one feature per channel and band");
static_assert(M::WELCH_STEP_SAMPLES * (M::WELCH_PIECES - 1) + WINDOW == SECTION, "the Welch pieces fill the section");
static_assert(M::TOTAL_LAST_BIN < WINDOW / 2, "the bands must be below half the sample rate");

// ---------------------------------------------------------------- quality text
inline const char *qualityName(int bit) {
  switch (bit) {
    case M::QUALITY_CLIPPING:   return "clipping";
    case M::QUALITY_FLAT:       return "flat line";
    case M::QUALITY_TOO_BIG:    return "too big (blink/movement)";
    case M::QUALITY_LINE_NOISE: return "strong 60 Hz";
    case M::QUALITY_GAP:        return "missing samples";
    default:                    return "?";
  }
}

// Turns quality flags into words, e.g. 5 -> "clipping + too big (blink/movement)"
inline void describeQuality(int flags, char *text, size_t size) {
  if (size == 0) {
    return;
  }
  text[0] = '\0';
  if (flags == 0) {
    snprintf(text, size, "good");
    return;
  }
  size_t used = 0;
  for (int bit = 1; bit <= M::QUALITY_GAP; bit <<= 1) {
    if ((flags & bit) && used < size) {
      int n = snprintf(text + used, size - used, "%s%s", used ? " + " : "", qualityName(bit));
      if (n > 0) {
        used += (size_t)n;
      }
    }
  }
}

// ------------------------------------------------------------------- results
struct ChannelResult {
  int quality;              // 0 = good, otherwise QUALITY_* bits
  int clippedSamples;
  double rmsUv;             // filtered signal
  double peakToPeakUv;      // filtered signal
  double lineNoiseUv;       // 60 Hz amplitude before filtering
  double relative[BANDS];   // theta, alpha, beta share of 1-40 Hz
};

struct SectionResult {
  int quality;                  // both channels' flags together (0 = good)
  ChannelResult channel[CHANNELS];
  double relative[FEATURES];    // Fp1 theta/alpha/beta, Fp2 theta/alpha/beta
};

// =============================================================================
//                            THE SECTION ANALYZER
// =============================================================================
// Holds the lookup tables and work memory (about 20 KB), so make ONE of these
// (as a global, not inside a function) and call begin() once.
class SectionAnalyzer {
 public:
  // Builds the Hann window and the cos/sin tables for the DFT.
  void begin() {
    for (int n = 0; n < WINDOW; n++) {
      double angle = 2.0 * M_PI * n / WINDOW;
      hann_[n] = 0.5 - 0.5 * cos(angle);  // "periodic" Hann, as scipy uses for Welch
      cos_[n] = (float)cos(angle);
      sin_[n] = (float)sin(angle);
    }
  }

  // Steps 1-7 for one channel. raw = SECTION readings in ADC mV, oldest first.
  // Afterwards, filtered[] holds this channel's filtered signal (µV).
  void processChannel(const float *raw, double uvPerMv, ChannelResult &out) {
    out.quality = 0;

    // 1. Clipping (on the raw ADC readings)
    int clipped = 0;
    for (int n = 0; n < SECTION; n++) {
      if (raw[n] <= M::CLIP_LOW_MV || raw[n] >= M::CLIP_HIGH_MV) {
        clipped++;
      }
    }
    out.clippedSamples = clipped;
    if (clipped > 0) {
      out.quality |= M::QUALITY_CLIPPING;
    }

    // 2. mV -> µV, then remove DC (subtract the mean)
    double sum = 0.0;
    for (int n = 0; n < SECTION; n++) {
      filtered[n] = (double)raw[n] * uvPerMv;
      sum += filtered[n];
    }
    double mean = sum / SECTION;
    for (int n = 0; n < SECTION; n++) {
      filtered[n] -= mean;
    }

    // 3. 60 Hz hum: DFT at 60 Hz. The cos/sin pair is turned one step per
    //    sample (a "rotating arrow"), which is the same as cos(2 pi 60 n / 250).
    double stepCos = cos(2.0 * M_PI * M::NOTCH_HZ / M::SAMPLE_RATE_HZ);
    double stepSin = sin(2.0 * M_PI * M::NOTCH_HZ / M::SAMPLE_RATE_HZ);
    double c = 1.0, s = 0.0, real = 0.0, imag = 0.0;
    for (int n = 0; n < SECTION; n++) {
      real += filtered[n] * c;
      imag += filtered[n] * s;
      double nextC = c * stepCos - s * stepSin;
      s = s * stepCos + c * stepSin;
      c = nextC;
    }
    out.lineNoiseUv = 2.0 * sqrt(real * real + imag * imag) / SECTION;
    if (out.lineNoiseUv > M::LINE_NOISE_MAX_UV) {
      out.quality |= M::QUALITY_LINE_NOISE;
    }

    // 4. Filter (in place), starting settled at the first value
    filterSettled();

    // 5. RMS and peak-to-peak of the filtered signal
    double squares = 0.0, lowest = filtered[0], highest = filtered[0];
    for (int n = 0; n < SECTION; n++) {
      squares += filtered[n] * filtered[n];
      if (filtered[n] < lowest) lowest = filtered[n];
      if (filtered[n] > highest) highest = filtered[n];
    }
    out.rmsUv = sqrt(squares / SECTION);
    out.peakToPeakUv = highest - lowest;
    if (out.rmsUv < M::FLAT_RMS_MIN_UV) {
      out.quality |= M::QUALITY_FLAT;
    }
    if (out.peakToPeakUv > M::PEAK_TO_PEAK_MAX_UV) {
      out.quality |= M::QUALITY_TOO_BIG;
    }

    // 6. Welch power: |DFT|^2 of each windowed piece, added up
    //    (dividing by the number of pieces doesn't change the shares in step 7)
    for (int k = 0; k <= M::TOTAL_LAST_BIN; k++) {
      power_[k] = 0.0;
    }
    for (int p = 0; p < M::WELCH_PIECES; p++) {
      const double *x = filtered + p * M::WELCH_STEP_SAMPLES;
      double pieceSum = 0.0;
      for (int n = 0; n < WINDOW; n++) {
        pieceSum += x[n];
      }
      double pieceMean = pieceSum / WINDOW;
      for (int n = 0; n < WINDOW; n++) {
        piece_[n] = (float)((x[n] - pieceMean) * hann_[n]);
      }
      // Only the bins from 1 Hz to 40 Hz are needed. The angle for bin k at
      // sample n is 2 pi k n / 500, so it is entry (k x n) mod 500 of the table.
      for (int k = M::TOTAL_FIRST_BIN; k <= M::TOTAL_LAST_BIN; k++) {
        float re = 0.0f, im = 0.0f;
        int index = 0;
        for (int n = 0; n < WINDOW; n++) {
          re += piece_[n] * cos_[index];
          im += piece_[n] * sin_[index];
          index += k;
          if (index >= WINDOW) {
            index -= WINDOW;
          }
        }
        power_[k] += (double)re * re + (double)im * im;
      }
    }

    // 7. Relative band power
    double total = 0.0;
    for (int k = M::TOTAL_FIRST_BIN; k <= M::TOTAL_LAST_BIN; k++) {
      total += power_[k];
    }
    for (int b = 0; b < BANDS; b++) {
      double band = 0.0;
      for (int k = M::BAND_FIRST_BIN[b]; k <= M::BAND_LAST_BIN[b]; k++) {
        band += power_[k];
      }
      out.relative[b] = (total > 0.0) ? band / total : NAN;
    }
  }

  // Both channels of one section. raw[0] = Fp1, raw[1] = Fp2 (SECTION values each).
  void processSection(const float *const raw[CHANNELS], double uvPerMv, SectionResult &out) {
    out.quality = 0;
    for (int ch = 0; ch < CHANNELS; ch++) {
      processChannel(raw[ch], uvPerMv, out.channel[ch]);
      out.quality |= out.channel[ch].quality;
      for (int b = 0; b < BANDS; b++) {
        out.relative[ch * BANDS + b] = out.channel[ch].relative[b];
      }
    }
  }

  double filtered[SECTION];  // the last processed channel: µV, mean removed, then filtered

 private:
  // The filter chain: biquads in "transposed direct form II", like
  // src/stage6_eeg_test/bandpass_filter.h and scipy.signal.sosfilt:
  //     y = b0*x + z1;   z1 = b1*x - a1*y + z2;   z2 = b2*x - a2*y
  void filterSettled() {
    double z1[M::FILTER_BIQUADS], z2[M::FILTER_BIQUADS];
    // Memory for an input that has been filtered[0] forever (BandpassFilter::settleAt)
    double x = filtered[0];
    for (int i = 0; i < M::FILTER_BIQUADS; i++) {
      const double *f = M::FILTER_SOS[i];  // b0, b1, b2, a1, a2
      double steadyGain = (f[0] + f[1] + f[2]) / (1.0 + f[3] + f[4]);
      double y = steadyGain * x;
      z2[i] = f[2] * x - f[4] * y;
      z1[i] = f[1] * x - f[3] * y + z2[i];
      x = y;
    }
    for (int n = 0; n < SECTION; n++) {
      double value = filtered[n];
      for (int i = 0; i < M::FILTER_BIQUADS; i++) {
        const double *f = M::FILTER_SOS[i];
        double y = f[0] * value + z1[i];
        z1[i] = f[1] * value - f[3] * y + z2[i];
        z2[i] = f[2] * value - f[4] * y;
        value = y;
      }
      filtered[n] = value;
    }
  }

  double hann_[WINDOW];
  float cos_[WINDOW];
  float sin_[WINDOW];
  float piece_[WINDOW];
  double power_[M::TOTAL_LAST_BIN + 1];
};

// =============================================================================
//                     BASELINE NORMALIZATION + THE MODEL
// =============================================================================

// features = log(relative / baseline median)   (0 = same as the baseline)
inline void normalize(const double relative[FEATURES], const double medians[FEATURES], double features[FEATURES]) {
  for (int i = 0; i < FEATURES; i++) {
    features[i] = log(relative[i] / medians[i]);
  }
}

// StandardScaler + logistic regression -> probability of "higher stress" (0 - 1)
inline double probability(const double features[FEATURES]) {
  double score = M::INTERCEPT;
  for (int i = 0; i < FEATURES; i++) {
    score += M::COEFFICIENTS[i] * (features[i] - M::SCALER_MEAN[i]) / M::SCALER_STD[i];
  }
  return 1.0 / (1.0 + exp(-score));
}

// The median of 'count' values (like numpy.median: the average of the two
// middle values when count is even). Sorts 'values' in place.
inline double median(double *values, int count) {
  if (count <= 0) {
    return NAN;
  }
  for (int i = 1; i < count; i++) {  // insertion sort: fine for 15 values
    double v = values[i];
    int j = i - 1;
    while (j >= 0 && values[j] > v) {
      values[j + 1] = values[j];
      j--;
    }
    values[j + 1] = v;
  }
  if (count % 2 == 1) {
    return values[count / 2];
  }
  return 0.5 * (values[count / 2 - 1] + values[count / 2]);
}

}  // namespace stress_dsp
