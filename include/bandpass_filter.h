// bandpass_filter.h
// =============================================================================
// A Butterworth BAND-PASS filter for one EEG channel (used by Stages 6, 7 and 8:
// the live-plot filter, the anti-aliasing low-pass and the fake EEG).
//
// A band-pass filter keeps the frequencies between a LOW and a HIGH cutoff and
// shrinks everything outside them. This one is two filters in a row:
//   1. a HIGH-PASS filter at the low cutoff  -> removes slow drift (below the band)
//   2. a LOW-PASS filter at the high cutoff  -> removes faster noise (above the band,
//                                               for example 60 Hz mains hum)
//
// "Butterworth" means the pass band is as flat as possible (no ripples). Right
// at each cutoff, the signal is shrunk to 70.7% of its size (-3 dB). Beyond
// the cutoff, the ORDER sets how steep the edge is: order N shrinks the signal
// by N x 20 dB per decade. For example, 10x beyond the cutoff:
//     order 1 -> 10 times smaller       order 4 -> 10,000 times smaller
// Higher orders give sharper edges, but more delay and more "ringing" (wobble)
// after a sudden jump. Orders 2 - 4 are common for EEG.
//
// For a narrow band (for example 8 - 12 Hz), the two edges overlap a little,
// so the middle of the band is shrunk slightly too (about 15% at order 4).
//
// How it works inside: an order-N Butterworth filter is a chain of small
// 2nd-order filters called "biquads" (plus one 1st-order filter when N is
// odd). Each one remembers its last two values and combines them with five
// numbers (coefficients) worked out in configure(). The math uses "double"
// (about 16 digits), because filters with a very low cutoff (like 0.5 Hz at
// 250 samples/s) lose accuracy with plain "float".
//
// How to use it:
//     BandpassFilter filter;
//     filter.configure(250, 1.0, 40.0, 4);  // samples/s, low Hz, high Hz, order (0 = off)
//     float out = filter.process(in);        // once for every sample, in order
// With a low cutoff of 0 it is a plain LOW-PASS filter (no high-pass part).
// Stages 6, 7 and 8 use that for anti-aliasing, before keeping every 8th sample.
// =============================================================================
#pragma once

#include <math.h>

class BandpassFilter {
 public:
  static constexpr int MAX_ORDER = 8;

  // Sets the filter up and clears its memory. order 0 = filter OFF (the signal
  // passes through unchanged). lowHz 0 = no high-pass (a plain low-pass).
  // Returns false, and changes nothing, if the numbers don't make sense:
  // 0 <= lowHz < highHz < half the sample rate.
  bool configure(float sampleRateHz, float lowHz, float highHz, int order) {
    if (order == 0) {
      sectionCount_ = 0;
      order_ = 0;
      return true;
    }
    if (order < 1 || order > MAX_ORDER || lowHz < 0.0f || lowHz >= highHz || highHz >= sampleRateHz / 2.0f) {
      return false;
    }
    sectionCount_ = 0;
    if (lowHz > 0.0f) {
      addButterworth(true, sampleRateHz, lowHz, order);  // high-pass at the low cutoff
    }
    addButterworth(false, sampleRateHz, highHz, order);  // low-pass at the high cutoff
    order_ = order;
    lowHz_ = lowHz;
    highHz_ = highHz;
    reset();
    return true;
  }

  // Forgets the past samples (use it when the signal jumps to a new source)
  void reset() {
    for (int i = 0; i < sectionCount_; i++) {
      sections_[i].z1 = 0.0;
      sections_[i].z2 = 0.0;
    }
  }

  // Sets the filter's memory as if the input had been 'value' forever, so a
  // low-pass starts right at the signal's level instead of slowly rising from 0.
  void settleAt(float value) {
    double x = value;
    for (int i = 0; i < sectionCount_; i++) {
      Biquad &s = sections_[i];
      double steadyGain = (s.b0 + s.b1 + s.b2) / (1.0 + s.a1 + s.a2);  // this step's gain for a constant
      double y = steadyGain * x;
      s.z2 = s.b2 * x - s.a2 * y;           // the memory values that give y for a constant x
      s.z1 = s.b1 * x - s.a1 * y + s.z2;
      x = y;                                // the next step sees this step's output
    }
  }

  // Filters ONE sample. Call it for every sample, in order.
  float process(float input) {
    double value = input;
    for (int i = 0; i < sectionCount_; i++) {
      value = sections_[i].process(value);
    }
    return (float)value;
  }

  bool isOn() const { return order_ > 0; }
  int order() const { return order_; }
  float lowHz() const { return lowHz_; }
  float highHz() const { return highHz_; }

 private:
  // One 2nd-order filter step ("biquad"), in the form called "transposed
  // direct form II". b0, b1, b2, a1, a2 are its coefficients; z1 and z2
  // remember what it needs from the previous samples.
  struct Biquad {
    double b0, b1, b2, a1, a2;
    double z1, z2;

    double process(double x) {
      double y = b0 * x + z1;
      z1 = b1 * x - a1 * y + z2;
      z2 = b2 * x - a2 * y;
      return y;
    }
  };

  // Adds the steps for one Butterworth high-pass or low-pass edge of order N.
  // Each pair of the filter's "poles" becomes one biquad with its own Q (how
  // peaky it is). The poles of a Butterworth filter sit evenly around a half
  // circle, at these angles from the negative real axis:
  //     angle_k = (N - 2k + 1) x pi / (2N),   k = 1 .. N/2,    Q_k = 1 / (2 cos(angle_k))
  // An odd N leaves one pole on the real axis: a 1st-order step.
  void addButterworth(bool highPass, double sampleRateHz, double cutoffHz, int order) {
    for (int k = 1; k <= order / 2; k++) {
      double angle = (order - 2 * k + 1) * M_PI / (2.0 * order);
      double q = 1.0 / (2.0 * cos(angle));
      sections_[sectionCount_++] = makeBiquad(highPass, sampleRateHz, cutoffHz, q);
    }
    if (order % 2 == 1) {
      sections_[sectionCount_++] = makeFirstOrder(highPass, sampleRateHz, cutoffHz);
    }
  }

  // A 2nd-order high-pass or low-pass step (formulas from Robert
  // Bristow-Johnson's "Audio EQ Cookbook"). They place the -3 dB point exactly
  // at cutoffHz.
  static Biquad makeBiquad(bool highPass, double sampleRateHz, double cutoffHz, double q) {
    double w0 = 2.0 * M_PI * cutoffHz / sampleRateHz;  // cutoff as an angle per sample
    double cosW0 = cos(w0);
    double alpha = sin(w0) / (2.0 * q);
    double a0 = 1.0 + alpha;

    Biquad s;
    if (highPass) {
      s.b0 = (1.0 + cosW0) / 2.0 / a0;
      s.b1 = -(1.0 + cosW0) / a0;
      s.b2 = (1.0 + cosW0) / 2.0 / a0;
    } else {
      s.b0 = (1.0 - cosW0) / 2.0 / a0;
      s.b1 = (1.0 - cosW0) / a0;
      s.b2 = (1.0 - cosW0) / 2.0 / a0;
    }
    s.a1 = -2.0 * cosW0 / a0;
    s.a2 = (1.0 - alpha) / a0;
    s.z1 = 0.0;
    s.z2 = 0.0;
    return s;
  }

  // A 1st-order high-pass or low-pass step, stored as a biquad whose last
  // coefficients are 0.
  static Biquad makeFirstOrder(bool highPass, double sampleRateHz, double cutoffHz) {
    double k = tan(M_PI * cutoffHz / sampleRateHz);
    Biquad s;
    if (highPass) {
      s.b0 = 1.0 / (k + 1.0);
      s.b1 = -s.b0;
    } else {
      s.b0 = k / (k + 1.0);
      s.b1 = s.b0;
    }
    s.b2 = 0.0;
    s.a1 = (k - 1.0) / (k + 1.0);
    s.a2 = 0.0;
    s.z1 = 0.0;
    s.z2 = 0.0;
    return s;
  }

  // Up to MAX_ORDER/2 biquads for each of the two edges
  Biquad sections_[MAX_ORDER + 1];
  int sectionCount_ = 0;
  int order_ = 0;
  float lowHz_ = 0.0f;
  float highHz_ = 0.0f;
};
