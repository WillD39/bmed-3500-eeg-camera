// fake_eeg.h
// =============================================================================
// STAGE 8 - the FAKE EEG signal (the same recipe as Stage 7), for testing
// without amp boards. The values are mV at the ADC pin, like the real pins.
//
//   background = white noise through a pink-noise (1/f) filter, 10 µV RMS
//   alpha      = white noise through a band-pass, 8.5 - 11.5 Hz, 8 µV RMS
//   beta       = white noise through a band-pass, 15 - 25 Hz, 3 µV RMS
//   + the ADC's own noise (1 mV RMS at the pin) and a DC level (~1.66 V)
// "Stressed" (fake_stress on) halves the alpha and doubles the beta, moving
// there smoothly in about 0.2 s.
//
// No Arduino functions: the random numbers come from a function you pass in,
// so the laptop test (python -m analysis.check_firmware) can use it too.
// =============================================================================
#pragma once

#include <math.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#include "bandpass_filter.h"  // (include/, shared with Stages 6 and 7)

class FakeEeg {
 public:
  // Sizes at the ELECTRODES, µV RMS (the same as Stage 7)
  static constexpr float BACKGROUND_UV = 10.0f;
  static constexpr float ALPHA_UV = 8.0f;
  static constexpr float BETA_UV = 3.0f;
  static constexpr float STRESS_ALPHA_FACTOR = 0.5f;  // alpha x 0.5 (power x 0.25)
  static constexpr float STRESS_BETA_FACTOR = 2.0f;   // beta x 2 (power x 4)
  static constexpr float ADC_NOISE_MV = 1.0f;
  static constexpr float DC_MV[2] = {1670.0f, 1655.0f};
  static constexpr float ADC_MAX_MV = 3100.0f;

  typedef float (*GaussianFunction)();  // returns a random number, average 0, RMS 1

  // sampleRateHz: 250. totalGain: amp gain x divider ratio (electrodes -> ADC pin).
  void begin(float sampleRateHz, float totalGain, GaussianFunction gaussian) {
    gaussian_ = gaussian;
    totalGain_ = totalGain;
    for (int ch = 0; ch < 2; ch++) {
      channel_[ch].alpha.configure(sampleRateHz, 8.5f, 11.5f, 2);
      channel_[ch].beta.configure(sampleRateHz, 15.0f, 25.0f, 2);
    }
    // Run each part on noise for a while and measure its RMS, so it can be
    // scaled to exactly the wanted size
    const int N = 6000, SKIP = 500;
    Channel test;
    test.alpha.configure(sampleRateHz, 8.5f, 11.5f, 2);
    test.beta.configure(sampleRateHz, 15.0f, 25.0f, 2);
    double pinkSq = 0, alphaSq = 0, betaSq = 0;
    for (int i = 0; i < N; i++) {
      float p = pink(test, gaussian_());
      float a = test.alpha.process(gaussian_());
      float b = test.beta.process(gaussian_());
      if (i >= SKIP) {
        pinkSq += p * p;
        alphaSq += a * a;
        betaSq += b * b;
      }
    }
    pinkScale_ = (float)(1.0 / sqrt(pinkSq / (N - SKIP)));
    alphaScale_ = (float)(1.0 / sqrt(alphaSq / (N - SKIP)));
    betaScale_ = (float)(1.0 / sqrt(betaSq / (N - SKIP)));
  }

  // One fake sample of both channels, in mV at the ADC pin
  void make(float mv[2], bool stressed) {
    float alphaTarget = stressed ? STRESS_ALPHA_FACTOR : 1.0f;
    float betaTarget = stressed ? STRESS_BETA_FACTOR : 1.0f;
    alphaGain_ += 0.02f * (alphaTarget - alphaGain_);
    betaGain_ += 0.02f * (betaTarget - betaGain_);
    for (int ch = 0; ch < 2; ch++) {
      Channel &c = channel_[ch];
      float uV = BACKGROUND_UV * pinkScale_ * pink(c, gaussian_()) +
                 ALPHA_UV * alphaGain_ * alphaScale_ * c.alpha.process(gaussian_()) +
                 BETA_UV * betaGain_ * betaScale_ * c.beta.process(gaussian_());
      float value = DC_MV[ch] + uV * totalGain_ / 1000.0f + ADC_NOISE_MV * gaussian_();
      mv[ch] = value < 0.0f ? 0.0f : (value > ADC_MAX_MV ? ADC_MAX_MV : value);  // the ADC's range
    }
  }

 private:
  struct Channel {
    float pink0 = 0, pink1 = 0, pink2 = 0;  // the pink-noise filter's memory
    BandpassFilter alpha;
    BandpassFilter beta;
  };

  // Pink (1/f) noise from white noise (Paul Kellet's "economy" filter)
  static float pink(Channel &c, float white) {
    c.pink0 = 0.99765f * c.pink0 + white * 0.0990460f;
    c.pink1 = 0.96300f * c.pink1 + white * 0.2965164f;
    c.pink2 = 0.57000f * c.pink2 + white * 1.0526913f;
    return c.pink0 + c.pink1 + c.pink2 + white * 0.1848f;
  }

  Channel channel_[2];
  GaussianFunction gaussian_ = nullptr;
  float totalGain_ = 1.0f;
  float pinkScale_ = 1, alphaScale_ = 1, betaScale_ = 1;
  float alphaGain_ = 1, betaGain_ = 1;
};
