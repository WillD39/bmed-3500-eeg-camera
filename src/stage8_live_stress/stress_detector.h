// stress_detector.h
// =============================================================================
// STAGE 8 - the live stress detector: baseline first, then one prediction per
// second. Feed it every EEG sample (both channels, ADC mV) with addSample();
// it tells you when something happened (a countdown second, a baseline
// section, the baseline done, a prediction).
//
//   COUNTDOWN (5 s)   "Sit still, eyes open" - gives the person time to settle
//   BASELINE  (60 s)  cut into 15 sections of 4 s, back to back. Each section
//                     gets its 6 relative band powers and quality checks,
//                     exactly like the baseline in python/analysis. The
//                     median of each feature over the GOOD sections is this
//                     person's "normal". Too few good sections (fewer than
//                     MIN_BASELINE_SECTIONS) -> the baseline starts again.
//   LIVE              every second: the most recent 4 s of both channels ->
//                     quality checks -> 6 features -> log(feature / median)
//                     -> model -> probability. If either channel fails a
//                     check: "poor signal", no prediction. A TRIGGER is asked
//                     for when the probability is at or above the threshold
//                     for TRIGGER_AFTER predictions in a row (then the count
//                     starts again from 0).
//
// Like stress_dsp.h, it uses no Arduino functions, so it can be tested on a
// laptop. Only ONE task may call its functions (Stage 8: the EEG task).
// =============================================================================
#pragma once

#include "stress_dsp.h"

namespace stress {

using namespace stress_dsp;

enum Phase : uint8_t {
  PHASE_IDLE,       // not started yet
  PHASE_COUNTDOWN,  // "Sit still, eyes open" countdown
  PHASE_BASELINE,   // recording the baseline
  PHASE_LIVE,       // predicting once per second
};

// What addSample() reports
enum Event : uint8_t {
  EVENT_NONE,
  EVENT_COUNTDOWN,          // one second of the countdown passed: see countdownLeft()
  EVENT_BASELINE_STARTED,   // the countdown ended, the baseline is being recorded now
  EVENT_BASELINE_SECTION,   // a baseline section was analysed: see lastSection()
  EVENT_BASELINE_DONE,      // the last baseline section was analysed AND the baseline is good -> LIVE
  EVENT_BASELINE_FAILED,    // the last baseline section was analysed, too few were good -> countdown again
  EVENT_PREDICTION,         // a live result (prediction or poor signal): see lastPrediction()
};

struct Prediction {
  int quality;                  // 0 = good signal (then there is a probability)
  double relative[FEATURES];    // the 6 relative band powers
  double features[FEATURES];    // log(relative / baseline median) - only when quality == 0
  double probability;           // -1 when the signal was poor (no prediction)
  int inARow;                   // predictions in a row at or above DECISION_THRESHOLD
  bool trigger;                 // true = this prediction asks for a camera trigger
};

class StressDetector {
 public:
  // ---- Settings (set them before begin()) ----
  int countdownSeconds = 5;
  int baselineSections = 15;                             // 15 x 4 s = 60 s
  int predictionStepSamples = M::SAMPLE_RATE_HZ;         // one prediction per second
  int triggerAfter = 3;                                  // predictions in a row at/above the threshold

  // uvPerMv: µV at the electrodes for 1 mV at the ADC = 1000 / (amp gain x divider ratio)
  void begin(double uvPerMv) {
    uvPerMv_ = uvPerMv;
    analyzer.begin();
    phase_ = PHASE_IDLE;
    ringCount_ = 0;
    ringNext_ = 0;
    samplesSinceGap_ = SECTION;  // no gap yet
  }

  // Starts (or restarts) the countdown, then the baseline. The old baseline is forgotten.
  void startBaseline() {
    phase_ = PHASE_COUNTDOWN;
    samplesInPhase_ = 0;
    sectionsDone_ = 0;
    goodSections_ = 0;
    haveMedians_ = false;
    inARow_ = 0;
  }

  // Give it EVERY sample, in order. samplesLostBefore = true if one or more
  // samples went missing just before this one (sections containing the gap
  // are rejected, like in Python).
  Event addSample(float mvFp1, float mvFp2, bool samplesLostBefore) {
    ring_[0][ringNext_] = mvFp1;
    ring_[1][ringNext_] = mvFp2;
    ringNext_ = (ringNext_ + 1) % SECTION;
    if (ringCount_ < SECTION) {
      ringCount_++;
    }
    if (samplesLostBefore) {
      samplesSinceGap_ = 0;
    }
    if (samplesSinceGap_ < SECTION) {
      samplesSinceGap_++;
    }

    switch (phase_) {
      case PHASE_IDLE:
        return EVENT_NONE;

      case PHASE_COUNTDOWN: {
        int fs = M::SAMPLE_RATE_HZ;
        if (samplesInPhase_ % fs == 0 && samplesInPhase_ < countdownSeconds * fs) {
          countdownLeft_ = countdownSeconds - samplesInPhase_ / fs;
          samplesInPhase_++;
          return EVENT_COUNTDOWN;
        }
        samplesInPhase_++;
        if (samplesInPhase_ >= countdownSeconds * fs) {
          phase_ = PHASE_BASELINE;
          samplesInPhase_ = 0;
          return EVENT_BASELINE_STARTED;
        }
        return EVENT_NONE;
      }

      case PHASE_BASELINE:
        samplesInPhase_++;
        if (samplesInPhase_ % SECTION != 0) {
          return EVENT_NONE;
        }
        // A full 4-s section of baseline has arrived: analyse it
        analyseLatest(lastSection_);
        sectionsDone_++;
        if (lastSection_.quality == 0) {
          for (int i = 0; i < FEATURES; i++) {
            baselineValues_[i][goodSections_] = lastSection_.relative[i];
          }
          goodSections_++;
        }
        if (sectionsDone_ < baselineSections) {
          return EVENT_BASELINE_SECTION;
        }
        if (goodSections_ < M::MIN_BASELINE_SECTIONS) {
          int sectionsTried = sectionsDone_, good = goodSections_;
          startBaseline();  // try again
          lastFailedSections_ = sectionsTried;
          lastFailedGood_ = good;
          return EVENT_BASELINE_FAILED;
        }
        for (int i = 0; i < FEATURES; i++) {
          double copy[MAX_BASELINE_SECTIONS];
          for (int s = 0; s < goodSections_; s++) {
            copy[s] = baselineValues_[i][s];
          }
          medians_[i] = median(copy, goodSections_);
        }
        haveMedians_ = true;
        phase_ = PHASE_LIVE;
        samplesInPhase_ = 0;
        inARow_ = 0;
        return EVENT_BASELINE_DONE;

      case PHASE_LIVE:
        samplesInPhase_++;
        if (samplesInPhase_ < predictionStepSamples) {
          return EVENT_NONE;
        }
        samplesInPhase_ = 0;
        predict();
        return EVENT_PREDICTION;
    }
    return EVENT_NONE;
  }

  // ---- What happened ----
  Phase phase() const { return phase_; }
  int countdownLeft() const { return countdownLeft_; }                  // EVENT_COUNTDOWN
  const SectionResult &lastSection() const { return lastSection_; }     // baseline sections
  int baselineSectionsDone() const { return sectionsDone_; }
  int baselineGoodSections() const { return goodSections_; }
  int failedSections() const { return lastFailedSections_; }            // EVENT_BASELINE_FAILED
  int failedGoodSections() const { return lastFailedGood_; }
  bool haveBaseline() const { return haveMedians_; }
  const double *baselineMedians() const { return medians_; }
  const Prediction &lastPrediction() const { return prediction_; }

  // The analyzer (public so the selftest can use it - from the same task!)
  SectionAnalyzer analyzer;

  static constexpr int MAX_BASELINE_SECTIONS = 60;

 private:
  // Copies the newest SECTION samples out of the ring buffer (oldest first)
  // and analyses them.
  void analyseLatest(SectionResult &result) {
    for (int n = 0; n < SECTION; n++) {
      int index = (ringNext_ + n) % SECTION;  // ringNext_ = the oldest sample once the ring is full
      window_[0][n] = ring_[0][index];
      window_[1][n] = ring_[1][index];
    }
    const float *raw[CHANNELS] = {window_[0], window_[1]};
    analyzer.processSection(raw, uvPerMv_, result);
    if (ringCount_ < SECTION || samplesSinceGap_ < SECTION) {
      result.quality |= M::QUALITY_GAP;  // the window isn't full, or contains lost samples
    }
  }

  void predict() {
    SectionResult section;
    analyseLatest(section);
    lastSection_ = section;
    Prediction &p = prediction_;
    p.quality = section.quality;
    for (int i = 0; i < FEATURES; i++) {
      p.relative[i] = section.relative[i];
      p.features[i] = NAN;
    }
    p.trigger = false;
    if (section.quality != 0) {
      p.probability = -1.0;  // poor signal: no prediction
      inARow_ = 0;           // a skipped prediction breaks the run
    } else {
      normalize(section.relative, medians_, p.features);
      p.probability = probability(p.features);
      if (p.probability >= M::DECISION_THRESHOLD) {
        inARow_++;
      } else {
        inARow_ = 0;
      }
      if (inARow_ >= triggerAfter) {
        p.trigger = true;
        p.inARow = inARow_;
        inARow_ = 0;  // the next trigger needs another full run
        return;
      }
    }
    p.inARow = inARow_;
  }

  double uvPerMv_ = 1.0;
  Phase phase_ = PHASE_IDLE;
  int samplesInPhase_ = 0;
  int countdownLeft_ = 0;

  float ring_[CHANNELS][SECTION];    // the newest 4 s of raw samples (a ring buffer)
  float window_[CHANNELS][SECTION];  // the same 4 s, copied out in time order
  int ringNext_ = 0;
  int ringCount_ = 0;
  int samplesSinceGap_ = SECTION;

  int sectionsDone_ = 0;
  int goodSections_ = 0;
  int lastFailedSections_ = 0;
  int lastFailedGood_ = 0;
  double baselineValues_[FEATURES][MAX_BASELINE_SECTIONS];
  double medians_[FEATURES] = {0};
  bool haveMedians_ = false;

  SectionResult lastSection_ = {};
  Prediction prediction_ = {};
  int inARow_ = 0;
};

}  // namespace stress
