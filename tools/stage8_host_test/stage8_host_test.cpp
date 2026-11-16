// stage8_host_test.cpp
// =============================================================================
// Runs Stage 8's stress code ON A LAPTOP (no board needed). It compiles the
// very same files the ESP32 uses:
//     src/stage8_live_stress/stress_dsp.h, stress_detector.h, stress_selftest.h, fake_eeg.h
//     include/stress_model.h, include/stress_model_testvector.h
//
// Don't run it by hand: python -m analysis.check_firmware compiles it, runs
// it, and compares everything with the Python analysis.
//
//   stage8_host_test selftest
//       the same check as the board's "selftest" command
//   stage8_host_test live raw.csv results.csv
//       about 3 minutes of the FAKE signal: countdown + 60 s baseline
//       (relaxed), 40 s relaxed, 40 s "stressed", 30 s relaxed. The detector
//       runs on it exactly as on the board. raw.csv gets every sample,
//       results.csv every baseline section and prediction.
// =============================================================================
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <random>

#include "fake_eeg.h"
#include "stress_detector.h"
#include "stress_selftest.h"

// The same gain numbers as the board: DIVIDER_RATIO, AMP_GAIN and TOTAL_GAIN
// come from include/hardware_config.h (the one place they are set), and
// UV_PER_MV is computed exactly like eeg_stress.cpp does (in float, then double).
#include "hardware_config.h"
const double UV_PER_MV = 1000.0 / TOTAL_GAIN;

static std::mt19937 generator(12345);
static std::normal_distribution<float> normal(0.0f, 1.0f);
float gaussian() { return normal(generator); }

static stress::StressDetector detector;  // big: keep it off the stack
static FakeEeg fake;

int runSelftest() {
  namespace TV = stress_testvector;
  detector.begin(UV_PER_MV);
  stress::SelftestResult r = stress::runSelftest(detector.analyzer);
  printf("source: %s\n", TV::SOURCE);
  printf("same_model: %s\n", r.sameModel ? "yes" : "no");
  printf("quality: %d (python %d)\n", r.quality, TV::EXPECTED_QUALITY);
  printf("max_filtered_diff_uv: %.3e\n", r.maxFilteredDiff);
  printf("max_stats_diff_uv: %.3e\n", r.maxStatsDiff);
  printf("max_relative_diff: %.3e\n", r.maxRelativeDiff);
  printf("max_feature_diff: %.3e\n", r.maxFeatureDiff);
  printf("features:");
  for (int i = 0; i < stress_dsp::FEATURES; i++) printf(" %.8f", r.features[i]);
  printf("\nprobability: %.8f (python %.8f, difference %.3e)\n", r.probability, TV::EXPECTED_PROBABILITY,
         r.probabilityDiff);
  printf("result: %s\n", r.pass ? "PASS" : "FAIL");
  return r.pass ? 0 : 1;
}

void writeRow(FILE *f, long sample, const char *type, int quality, const double *relative, const double *features,
              double probability, int inARow, bool trigger) {
  fprintf(f, "%ld,%s,%d", sample, type, quality);
  for (int i = 0; i < stress_dsp::FEATURES; i++) fprintf(f, ",%.10g", relative ? relative[i] : 0.0);
  for (int i = 0; i < stress_dsp::FEATURES; i++) {
    if (features && quality == 0) fprintf(f, ",%.10g", features[i]); else fprintf(f, ",");
  }
  if (probability >= 0.0) fprintf(f, ",%.10g", probability); else fprintf(f, ",");
  fprintf(f, ",%d,%d\n", inARow, trigger ? 1 : 0);
}

int runLive(const char *rawPath, const char *resultsPath) {
  const int FS = stress_model::SAMPLE_RATE_HZ;
  const int COUNTDOWN_S = 5, BASELINE_S = 60;
  // The stressed part: from 105 s to 145 s after the start
  const long STRESS_START = (long)(COUNTDOWN_S + BASELINE_S + 40) * FS;
  const long STRESS_END = STRESS_START + 40L * FS;
  const long TOTAL = STRESS_END + 30L * FS;

  FILE *raw = fopen(rawPath, "w");
  FILE *results = fopen(resultsPath, "w");
  if (!raw || !results) {
    printf("could not create the output files\n");
    return 2;
  }
  fake.begin((float)FS, TOTAL_GAIN, gaussian);
  detector.countdownSeconds = COUNTDOWN_S;
  detector.baselineSections = BASELINE_S / 4;
  detector.predictionStepSamples = FS;
  detector.triggerAfter = 3;
  detector.begin(UV_PER_MV);
  detector.startBaseline();

  fprintf(raw, "# uv_per_mv=%.17g\nsample,fp1_mv,fp2_mv,stressed\n", UV_PER_MV);
  fprintf(results, "sample,type,quality");
  for (int i = 0; i < stress_dsp::FEATURES; i++) fprintf(results, ",rel_%s", stress_model::FEATURE_NAMES[i]);
  for (int i = 0; i < stress_dsp::FEATURES; i++) fprintf(results, ",feat_%s", stress_model::FEATURE_NAMES[i]);
  fprintf(results, ",probability,in_a_row,trigger\n");

  int triggers = 0, predictions = 0;
  for (long n = 0; n < TOTAL; n++) {
    bool stressed = n >= STRESS_START && n < STRESS_END;
    float mv[2];
    fake.make(mv, stressed);
    fprintf(raw, "%ld,%.9g,%.9g,%d\n", n, mv[0], mv[1], stressed ? 1 : 0);
    stress::Event event = detector.addSample(mv[0], mv[1], false);
    if (event == stress::EVENT_BASELINE_SECTION || event == stress::EVENT_BASELINE_DONE ||
        event == stress::EVENT_BASELINE_FAILED) {
      const stress_dsp::SectionResult &s = detector.lastSection();
      writeRow(results, n, "baseline_section", s.quality, s.relative, nullptr, -1.0, 0, false);
    }
    if (event == stress::EVENT_BASELINE_DONE) {
      writeRow(results, n, "baseline_medians", 0, detector.baselineMedians(), nullptr, -1.0, 0, false);
    }
    if (event == stress::EVENT_BASELINE_FAILED) {
      printf("baseline FAILED at sample %ld\n", n);
    }
    if (event == stress::EVENT_PREDICTION) {
      const stress::Prediction &p = detector.lastPrediction();
      writeRow(results, n, p.quality == 0 ? "prediction" : "poor_signal", p.quality, p.relative, p.features,
               p.probability, p.inARow, p.trigger);
      predictions++;
      triggers += p.trigger ? 1 : 0;
    }
  }
  fclose(raw);
  fclose(results);
  printf("samples: %ld, predictions: %d, triggers: %d\n", TOTAL, predictions, triggers);
  return 0;
}

int main(int argc, char **argv) {
  if (argc >= 2 && strcmp(argv[1], "selftest") == 0) {
    return runSelftest();
  }
  if (argc >= 4 && strcmp(argv[1], "live") == 0) {
    return runLive(argv[2], argv[3]);
  }
  printf("usage: stage8_host_test selftest | live raw.csv results.csv\n");
  return 2;
}
