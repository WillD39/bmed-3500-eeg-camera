// notch_filter.h
// =============================================================================
// A NOTCH filter: removes one frequency (here 60 Hz mains hum) and almost
// nothing else (used by Stage 6, together with bandpass_filter.h. Both files
// live in include/ because Stages 7 and 8 use bandpass_filter.h too).
//
// Why a notch: a low-pass filter shrinks 60 Hz only a little when its cutoff is
// close to 60 Hz (a 40 Hz, order 4 low-pass: 60 Hz -> about 1/9). A notch is a
// very narrow, very deep cut placed exactly at 60 Hz:
//     with Q = 10 (the cut is 6 Hz wide, 57 - 63 Hz):
//       60 Hz (+/- 0.02 Hz)  -> about 1/100   (-40 dB)
//       59.9 or 60.1 Hz      -> about 1/20    (-26 dB)
//       55 Hz -> 93% kept,  40 Hz and below -> 100% kept
// "Q" sets how narrow the cut is: the width is the notch frequency / Q. A
// higher Q is narrower, but then it only works if the mains frequency is
// exactly 60.00 Hz. Q = 10 is a safe choice.
//
// How to use it:
//     NotchFilter notch;
//     notch.configure(250, 60, 10);   // samples/s, notch Hz (0 = off), Q
//     float out = notch.process(in);  // once for every sample, in order
// =============================================================================
#pragma once

#include <math.h>

class NotchFilter {
 public:
  // Sets the notch up and clears its memory. notchHz 0 = off (the signal
  // passes through unchanged). Returns false, and changes nothing, if
  // notchHz is not below half the sample rate or q is not positive.
  bool configure(float sampleRateHz, float notchHz, float q) {
    if (notchHz <= 0.0f) {
      notchHz_ = 0.0f;
      return true;
    }
    if (notchHz >= sampleRateHz / 2.0f || q <= 0.0f) {
      return false;
    }
    // Formulas from Robert Bristow-Johnson's "Audio EQ Cookbook" (notch)
    double w0 = 2.0 * M_PI * notchHz / sampleRateHz;  // notch frequency as an angle per sample
    double cosW0 = cos(w0);
    double alpha = sin(w0) / (2.0 * q);
    double a0 = 1.0 + alpha;
    b0_ = 1.0 / a0;
    b1_ = -2.0 * cosW0 / a0;
    b2_ = 1.0 / a0;
    a1_ = -2.0 * cosW0 / a0;
    a2_ = (1.0 - alpha) / a0;
    notchHz_ = notchHz;
    reset();
    return true;
  }

  // Forgets the past samples
  void reset() {
    z1_ = 0.0;
    z2_ = 0.0;
  }

  // Filters ONE sample. Call it for every sample, in order.
  float process(float input) {
    if (!isOn()) {
      return input;
    }
    // Same "biquad" step as in bandpass_filter.h (transposed direct form II)
    double y = b0_ * input + z1_;
    z1_ = b1_ * input - a1_ * y + z2_;
    z2_ = b2_ * input - a2_ * y;
    return (float)y;
  }

  bool isOn() const { return notchHz_ > 0.0f; }
  float notchHz() const { return notchHz_; }

 private:
  double b0_ = 1.0, b1_ = 0.0, b2_ = 0.0, a1_ = 0.0, a2_ = 0.0;  // coefficients
  double z1_ = 0.0, z2_ = 0.0;                                   // memory
  float notchHz_ = 0.0f;
};
