// =============================================================================
// STAGE 8 - LIVE EEG STRESS DETECTION (RECORDING mode only)
//
// What this file does:
//   1. SAMPLING, exactly like Stage 7: the ADC reads Fp1 (A0) and Fp2 (A1)
//      2000 times per second (hardware timer), a digital anti-aliasing
//      low-pass removes everything above 80 Hz, and every 8th value is kept:
//      250 samples per second per channel, in ADC millivolts. (Or the FAKE
//      signal from fake_eeg.h, for testing without amp boards.)
//   2. THE EEG TASK feeds every sample to the stress detector
//      (stress_detector.h, which uses the math in stress_dsp.h):
//        - a 5 s countdown ("Sit still, eyes open"), then a 60 s BASELINE:
//          15 sections of 4 s, the median of each feature over the good ones
//        - then LIVE: every second, the latest 4 s -> quality checks ->
//          6 features -> log(feature / baseline median) -> the model from
//          include/stress_model.h -> probability of "higher stress"
//        - "Poor signal" (either channel fails a check) = no prediction
//        - probability >= DECISION_THRESHOLD for 3 predictions in a row ->
//          sendTrigger(probability, TRIGGER_FROM_EEG). The camera's 10 s
//          cooldown still applies.
//      It prints one readable line per prediction, and puts one log entry
//      per baseline section / prediction in a queue. The CAMERA task writes
//      those to stress_log.csv: this file NEVER touches the SD card.
//
// Commands (handled here, typed in RECORDING mode + Enter):
//   selftest           check this code against Python's numbers (test vector)
//   rebaseline         record a new 60 s baseline
//   fake               fake signal on/off (also "fake on", "fake off"). Starts a new baseline.
//   fake_stress on     fake signal: "stressed" (less alpha, more beta)
//   fake_stress off    fake signal: relaxed
//
// Tasks: samplingTask (priority 10) and eegTask (priority 3) both run on
// core 1, like loop(). The camera task has core 0 to itself.
// =============================================================================

#include "stage8.h"

#include <esp_arduino_version.h>
#include <esp_random.h>       // esp_random(): random numbers for the fake signal
#include <freertos/queue.h>

#include "../stage6_eeg_test/bandpass_filter.h"  // the anti-aliasing low-pass (same as Stage 6/7)
#include "fake_eeg.h"
#include "stress_detector.h"
#include "stress_selftest.h"

#if ESP_ARDUINO_VERSION_MAJOR < 3
#error "Stage 8 needs ESP32 Arduino core 3.x or newer (the hardware timer functions changed in 3.0)."
#endif

// ============================== SETTINGS =====================================
// ---- Pins (same as Stage 6/7) ----
const uint8_t EEG_CH1_PIN = A0;  // Fp1 = A0 = D0 = GPIO 1
const uint8_t EEG_CH2_PIN = A1;  // Fp2 = A1 = D1 = GPIO 2

// ---- Sampling (same as Stage 7, so the live data matches the recordings) ----
const int OVERSAMPLE_FACTOR = 8;          // the ADC runs 8x faster: 2000 readings/s per channel
const float ANTI_ALIAS_CUTOFF_HZ = 80.0;  // low-pass before keeping every 8th value
const int ANTI_ALIAS_ORDER = 8;

// ---- Voltage divider + gain (MUST match Stage 7 and the real amp boards) ----
// The features don't depend on the gain, but the "poor signal" limits are in
// µV, so a wrong gain makes the quality checks wrong.
const float DIVIDER_R_TOP_OHMS    = 10000.0;  // amp output -> ADC pin
const float DIVIDER_R_BOTTOM_OHMS = 20000.0;  // ADC pin -> GND
const float DIVIDER_RATIO = DIVIDER_R_BOTTOM_OHMS / (DIVIDER_R_TOP_OHMS + DIVIDER_R_BOTTOM_OHMS);  // 0.667
const float AMP_GAIN = 1990.0;                // gain of one amp board ("Inst Amp Gain" pot!)
const float TOTAL_GAIN = AMP_GAIN * DIVIDER_RATIO;  // electrodes -> ADC pin

// ---- Stress detection ----
const int COUNTDOWN_SECONDS = 5;          // "Sit still, eyes open" before the baseline
const int BASELINE_SECONDS = 60;          // baseline length (a multiple of 4 s)
const int TRIGGER_AFTER_PREDICTIONS = 3;  // high predictions in a row needed for a trigger
const bool START_WITH_FAKE_SIGNAL = false;  // true = use the fake signal from the start
const bool PRINT_BASELINE_SECTIONS = true;  // one line per 4-s baseline section

// ---- Other ----
const int SAMPLE_QUEUE_LENGTH = 500;      // samples waiting for the EEG task (= 2 s)
const int STRESS_LOG_QUEUE_LENGTH = 40;   // log entries waiting for the camera task (= 40 s)
const int SAMPLING_TASK_PRIORITY = 10;    // higher than everything else on core 1
const int EEG_TASK_PRIORITY = 3;          // above loop() (1) and the button task (2)

// ============================ DERIVED NUMBERS ================================
namespace M = stress_model;
const int SAMPLE_RATE_HZ = M::SAMPLE_RATE_HZ;                        // 250
const int ADC_SAMPLE_RATE_HZ = SAMPLE_RATE_HZ * OVERSAMPLE_FACTOR;   // 2000
const double UV_PER_MV = 1000.0 / TOTAL_GAIN;                        // ADC mV -> µV at the electrodes
const int SECTION_SECONDS = M::SECTION_SAMPLES / M::SAMPLE_RATE_HZ;  // 4
const uint8_t CHANNEL_PINS[2] = {EEG_CH1_PIN, EEG_CH2_PIN};

static_assert(M::NUM_CHANNELS == 2, "Stage 8 reads two channels");
static_assert(M::NUM_FEATURES == 6, "the stress log has 6 feature columns");
static_assert(BASELINE_SECONDS % 4 == 0, "BASELINE_SECONDS must be a multiple of 4 (the section length)");
static_assert(BASELINE_SECONDS / 4 <= stress::StressDetector::MAX_BASELINE_SECTIONS, "baseline too long");

// =============================================================================
//                                SAMPLING
//                  (the same method as Stage 7 - see there)
// =============================================================================
struct Sample {
  uint32_t number;  // timer ticks / OVERSAMPLE_FACTOR: a lost sample leaves a gap
  float mV[2];      // Fp1, Fp2 at the ADC pins (mV)
};

QueueHandle_t sampleQueue = NULL;        // samplingTask -> eegTask
TaskHandle_t samplingTaskHandle = NULL;  // the timer interrupt wakes this task
hw_timer_t *sampleTimer = NULL;

volatile bool useFakeSignal = false;
volatile bool fakeStress = false;
volatile uint32_t queueOverflows = 0;  // samples lost because the queue was full
volatile uint32_t lateTicks = 0;       // ADC timer ticks the sampling task was too late for

BandpassFilter antiAlias[2];  // the anti-aliasing low-pass, one per channel
FakeEeg fakeEeg;              // the fake signal (only samplingTask uses it after start-up)

// A random number from a bell curve with average 0 and RMS 1 (Box-Muller method)
float randomGaussian() {
  float u1 = (esp_random() + 1.0f) / 4294967296.0f;  // 0 < u1 <= 1 (log(0) is undefined)
  float u2 = esp_random() / 4294967296.0f;
  return sqrtf(-2.0f * logf(u1)) * cosf(2.0f * (float)M_PI * u2);
}

// The hardware timer calls this 2000 times per second. It only wakes samplingTask.
void ARDUINO_ISR_ATTR onSampleTimer() {
  BaseType_t higherPriorityTaskWoken = pdFALSE;
  vTaskNotifyGiveFromISR(samplingTaskHandle, &higherPriorityTaskWoken);
  portYIELD_FROM_ISR(higherPriorityTaskWoken);
}

// Wakes 2000 times per second: reads both pins and low-pass filters them.
// Every OVERSAMPLE_FACTOR-th tick it sends one Sample to the EEG task.
void samplingTask(void *parameter) {
  uint32_t tickCount = 0;
  uint32_t nextOutputTick = OVERSAMPLE_FACTOR;
  float smoothedMv[2] = {0.0f, 0.0f};
  bool startFiltersAtSignal = true;

  while (true) {
    uint32_t ticks = ulTaskNotifyTake(pdTRUE, portMAX_DELAY);  // normally 1
    if (ticks > 1) {
      lateTicks = lateTicks + (ticks - 1);
    }
    tickCount += ticks;

    bool fake = useFakeSignal;
    if (fake) {
      startFiltersAtSignal = true;
    } else {
      for (int ch = 0; ch < 2; ch++) {
        float mV = analogReadMilliVolts(CHANNEL_PINS[ch]);
        if (startFiltersAtSignal) {
          antiAlias[ch].settleAt(mV);  // start at the signal's level, not at 0 mV
        }
        smoothedMv[ch] = antiAlias[ch].process(mV);
      }
      startFiltersAtSignal = false;
    }

    if (tickCount < nextOutputTick) {
      continue;
    }
    Sample sample;
    sample.number = tickCount / OVERSAMPLE_FACTOR;
    nextOutputTick = (sample.number + 1) * OVERSAMPLE_FACTOR;
    if (fake) {
      fakeEeg.make(sample.mV, fakeStress);
    } else {
      sample.mV[0] = smoothedMv[0];
      sample.mV[1] = smoothedMv[1];
    }
    if (xQueueSend(sampleQueue, &sample, 0) != pdTRUE) {
      queueOverflows = queueOverflows + 1;  // the EEG task fell 2 s behind: this sample is lost
    }
  }
}

// =============================================================================
//                       THE EEG TASK + THE STRESS DETECTOR
// =============================================================================
stress::StressDetector detector;  // big (about 40 KB), so it's a global. Only eegTask uses it.
QueueHandle_t stressLogQueue = NULL;  // eegTask -> camera task (stress_log.csv)

// Requests from loop() to the EEG task (the detector belongs to the EEG task)
volatile bool eegStarted = false;
volatile bool eegStopped = false;
volatile bool rebaselineRequested = false;
volatile bool selftestRequested = false;

// Copies for the 's' status (written by the EEG task)
volatile uint8_t statusPhase = stress::PHASE_IDLE;
volatile int statusSectionsDone = 0, statusGoodSections = 0;
volatile float statusLastProbability = -1.0f;
volatile int statusLastQuality = 0, statusInARow = 0;
volatile uint32_t predictionCount = 0, poorSignalCount = 0, triggersSent = 0, triggersNotQueued = 0;
volatile uint32_t lostSamples = 0, logEntriesDropped = 0, baselineAttempts = 0;
float baselineMediansCopy[6] = {0};  // written once per baseline, before statusPhase becomes LIVE

uint8_t signalCode() {
  return useFakeSignal ? (fakeStress ? 2 : 1) : 0;
}

const char *signalName(uint8_t code) {
  return code == 0 ? "real" : (code == 1 ? "fake" : "fake_stressed");
}

float secondsNow() {
  return millis() / 1000.0f;
}

// Puts one entry in the stress log queue (never waits: if the camera task is
// 40 entries behind, the entry is dropped and counted)
void queueLogEntry(uint8_t type, const stress::SectionResult *section, const double *relative,
                   const stress::Prediction *prediction, bool triggerSent) {
  StressLogEntry e;
  e.ms = millis();
  e.type = type;
  e.quality = section ? (uint8_t)section->quality : (prediction ? (uint8_t)prediction->quality : 0);
  e.inARow = prediction ? (uint8_t)prediction->inARow : 0;
  e.signal = signalCode();
  e.triggerSent = triggerSent;
  e.probability = (prediction && prediction->probability >= 0.0) ? (float)prediction->probability : NAN;
  for (int i = 0; i < 6; i++) {
    e.relative[i] = relative ? (float)relative[i] : NAN;
    e.features[i] = (prediction && prediction->quality == 0) ? (float)prediction->features[i] : NAN;
  }
  if (stressLogQueue == NULL || xQueueSend(stressLogQueue, &e, 0) != pdTRUE) {
    logEntriesDropped = logEntriesDropped + 1;
  }
}

// "Fp1: too big (blink/movement); Fp2: good"
void describeChannels(const stress::SectionResult &s, char *text, size_t size) {
  char a[64], b[64];
  stress_dsp::describeQuality(s.channel[0].quality, a, sizeof(a));
  stress_dsp::describeQuality(s.channel[1].quality, b, sizeof(b));
  // A gap is found for the whole section, not per channel
  if ((s.quality & M::QUALITY_GAP) && !(s.channel[0].quality & M::QUALITY_GAP)) {
    snprintf(text, size, "Fp1: %s; Fp2: %s; lost samples", a, b);
  } else {
    snprintf(text, size, "Fp1: %s; Fp2: %s", a, b);
  }
}

void printBaselineSection(int number, int total) {
  const stress::SectionResult &s = detector.lastSection();
  if (PRINT_BASELINE_SECTIONS) {
    int secondsLeft = (total - number) * SECTION_SECONDS;
    if (s.quality == 0) {
      Serial.printf("[BASELINE] section %d/%d good (%d s left)\n", number, total, secondsLeft);
    } else {
      char text[160];
      describeChannels(s, text, sizeof(text));
      Serial.printf("[BASELINE] section %d/%d REJECTED - %s (%d s left)\n", number, total, text, secondsLeft);
    }
  }
  queueLogEntry(STRESS_LOG_BASELINE_SECTION, &s, s.relative, NULL, false);
}

// One readable line per live prediction
void printPrediction(const stress::Prediction &p, bool triggerQueued) {
  if (p.quality != 0) {
    char text[160];
    describeChannels(detector.lastSection(), text, sizeof(text));
    Serial.printf("[EEG] %7.1f s  Poor signal - no prediction (%s)\n", secondsNow(), text);
    return;
  }
  char bar[11];
  int filled = (int)(p.probability * 10.0 + 0.5);
  for (int i = 0; i < 10; i++) {
    bar[i] = i < filled ? '#' : '-';
  }
  bar[10] = '\0';
  Serial.printf("[EEG] %7.1f s  p=%.2f [%s] %d/%d high | Fp1 th %+.2f al %+.2f be %+.2f | Fp2 th %+.2f al %+.2f be %+.2f%s\n",
                secondsNow(), p.probability, bar, p.inARow, TRIGGER_AFTER_PREDICTIONS, p.features[0],
                p.features[1], p.features[2], p.features[3], p.features[4], p.features[5],
                p.trigger ? (triggerQueued ? "  -> TRIGGER sent to the camera" : "  -> TRIGGER (queue full, dropped)") : "");
}

void handleDetectorEvent(stress::Event event) {
  switch (event) {
    case stress::EVENT_COUNTDOWN:
      if (detector.countdownLeft() == COUNTDOWN_SECONDS) {
        baselineAttempts = baselineAttempts + 1;
        Serial.printf("\n[BASELINE] Sit still, eyes open, relax. The %d s baseline starts in %d...\n",
                      BASELINE_SECONDS, detector.countdownLeft());
      } else {
        Serial.printf("[BASELINE] %d...\n", detector.countdownLeft());
      }
      break;

    case stress::EVENT_BASELINE_STARTED:
      Serial.printf("[BASELINE] Recording the baseline NOW (%d s). Sit still, eyes open, relax. (signal: %s)\n",
                    BASELINE_SECONDS, signalName(signalCode()));
      break;

    case stress::EVENT_BASELINE_SECTION:
      printBaselineSection(detector.baselineSectionsDone(), BASELINE_SECONDS / SECTION_SECONDS);
      break;

    case stress::EVENT_BASELINE_DONE: {
      printBaselineSection(detector.baselineSectionsDone(), BASELINE_SECONDS / SECTION_SECONDS);
      const double *medians = detector.baselineMedians();
      for (int i = 0; i < 6; i++) {
        baselineMediansCopy[i] = (float)medians[i];
      }
      queueLogEntry(STRESS_LOG_BASELINE_MEDIANS, NULL, medians, NULL, false);
      Serial.printf("[BASELINE] DONE: %d of %d sections good. Baseline (median relative power):\n",
                    detector.baselineGoodSections(), BASELINE_SECONDS / SECTION_SECONDS);
      Serial.printf("[BASELINE]   Fp1 theta %.3f alpha %.3f beta %.3f | Fp2 theta %.3f alpha %.3f beta %.3f\n",
                    medians[0], medians[1], medians[2], medians[3], medians[4], medians[5]);
      Serial.printf("[EEG] Live stress detection ON: one prediction per second (latest %d s). "
                    "%d in a row with p >= %.2f -> camera trigger.\n\n",
                    SECTION_SECONDS, TRIGGER_AFTER_PREDICTIONS, M::DECISION_THRESHOLD);
      break;
    }

    case stress::EVENT_BASELINE_FAILED:
      printBaselineSection(detector.failedSections(), BASELINE_SECONDS / SECTION_SECONDS);
      Serial.printf("[BASELINE] FAILED: only %d of %d sections were good (need %d). Check the electrodes "
                    "(or type fake + Enter to test with the fake signal). Starting again...\n",
                    detector.failedGoodSections(), detector.failedSections(), M::MIN_BASELINE_SECTIONS);
      break;

    case stress::EVENT_PREDICTION: {
      const stress::Prediction &p = detector.lastPrediction();
      bool queued = false;
      if (p.trigger) {
        queued = sendTrigger((float)p.probability, TRIGGER_FROM_EEG);
        if (queued) {
          triggersSent = triggersSent + 1;
        } else {
          triggersNotQueued = triggersNotQueued + 1;
        }
      }
      if (p.quality == 0) {
        predictionCount = predictionCount + 1;
        statusLastProbability = (float)p.probability;
      } else {
        poorSignalCount = poorSignalCount + 1;
        statusLastProbability = -1.0f;
      }
      statusLastQuality = p.quality;
      statusInARow = p.inARow;
      printPrediction(p, queued);
      queueLogEntry(p.quality == 0 ? STRESS_LOG_PREDICTION : STRESS_LOG_POOR_SIGNAL, &detector.lastSection(),
                    p.relative, &p, queued);
      break;
    }

    default:
      break;
  }
}

// The "selftest" command: the board's own math on the test section from
// include/stress_model_testvector.h, compared with Python's numbers.
void runAndPrintSelftest() {
  namespace TV = stress_testvector;
  Serial.println("\n[SELFTEST] Running the stress math on the test section from Python...");
  Serial.printf("[SELFTEST] Test section: %s\n", TV::SOURCE);
  unsigned long startUs = micros();
  stress::SelftestResult r = stress::runSelftest(detector.analyzer);
  unsigned long tookUs = micros() - startUs;
  if (!r.sameModel) {
    Serial.printf("[SELFTEST] WARNING: the test vector was made with model %s, but stress_model.h is %s.\n",
                  TV::MODEL_VERSION, M::MODEL_VERSION);
    Serial.println("[SELFTEST]          Run the Python analysis again (it writes both files together).");
  }
  char ours[64], python[64];
  stress_dsp::describeQuality(r.quality, ours, sizeof(ours));
  stress_dsp::describeQuality(TV::EXPECTED_QUALITY, python, sizeof(python));
  Serial.printf("[SELFTEST] quality:            board %s, Python %s\n", ours, python);
  Serial.printf("[SELFTEST] filtered samples:   max difference %.7f uV\n", r.maxFilteredDiff);
  Serial.printf("[SELFTEST] RMS, p-p, 60 Hz:    max difference %.7f uV\n", r.maxStatsDiff);
  Serial.printf("[SELFTEST] relative powers:    max difference %.8f\n", r.maxRelativeDiff);
  Serial.printf("[SELFTEST] features (board):   %+.5f %+.5f %+.5f %+.5f %+.5f %+.5f\n", r.features[0],
                r.features[1], r.features[2], r.features[3], r.features[4], r.features[5]);
  Serial.printf("[SELFTEST] features (Python):  %+.5f %+.5f %+.5f %+.5f %+.5f %+.5f\n", TV::EXPECTED_FEATURES[0],
                TV::EXPECTED_FEATURES[1], TV::EXPECTED_FEATURES[2], TV::EXPECTED_FEATURES[3],
                TV::EXPECTED_FEATURES[4], TV::EXPECTED_FEATURES[5]);
  Serial.printf("[SELFTEST] probability:        board %.6f, Python %.6f\n", r.probability, TV::EXPECTED_PROBABILITY);
  Serial.printf("[SELFTEST] one 4-s section took %.1f ms to analyse\n", tookUs / 1000.0f);
  Serial.printf("[SELFTEST] %s: max feature difference %.7f (limit %.4f), probability difference %.7f (limit %.4f)\n\n",
                r.pass ? "PASS" : "FAIL", r.maxFeatureDiff, TV::FEATURE_TOLERANCE, r.probabilityDiff,
                TV::PROBABILITY_TOLERANCE);
}

// Once per second: warn if samples were lost
void reportSamplingProblems() {
  static unsigned long lastCheckMs = 0;
  static uint32_t lastOverflows = 0, lastLate = 0, lastDropped = 0;
  if (millis() - lastCheckMs < 1000) {
    return;
  }
  lastCheckMs = millis();
  uint32_t overflows = queueOverflows, late = lateTicks, dropped = logEntriesDropped;
  if (overflows != lastOverflows) {
    Serial.printf("[EEG] WARNING: %lu sample(s) lost (the EEG task fell behind)\n",
                  (unsigned long)(overflows - lastOverflows));
    lastOverflows = overflows;
  }
  if (late != lastLate) {
    Serial.printf("[EEG] WARNING: %lu ADC reading(s) late (the sampling task missed timer ticks)\n",
                  (unsigned long)(late - lastLate));
    lastLate = late;
  }
  if (dropped != lastDropped) {
    Serial.printf("[EEG] WARNING: %lu stress log line(s) dropped (the camera task fell behind)\n",
                  (unsigned long)(dropped - lastDropped));
    lastDropped = dropped;
  }
}

// THE EEG TASK: takes every sample out of the queue and gives it to the detector
void eegTask(void *parameter) {
  uint32_t lastNumber = 0;
  bool haveLast = false;
  detector.startBaseline();

  while (true) {
    if (eegStopped) {
      // Mode switch coming: keep emptying the queue, do nothing else
      Sample dummy;
      while (xQueueReceive(sampleQueue, &dummy, 0) == pdTRUE) {
      }
      vTaskDelay(pdMS_TO_TICKS(50));
      continue;
    }
    if (selftestRequested) {
      selftestRequested = false;
      runAndPrintSelftest();  // ~50 ms; the samples wait in the queue meanwhile
    }
    if (rebaselineRequested) {
      rebaselineRequested = false;
      detector.startBaseline();
      Serial.println("[BASELINE] Starting a new baseline.");
    }

    Sample sample;
    if (xQueueReceive(sampleQueue, &sample, pdMS_TO_TICKS(100)) != pdTRUE) {
      continue;
    }
    bool lost = haveLast && sample.number != lastNumber + 1;
    if (lost) {
      lostSamples = lostSamples + (sample.number - lastNumber - 1);
    }
    lastNumber = sample.number;
    haveLast = true;

    stress::Event event = detector.addSample(sample.mV[0], sample.mV[1], lost);
    if (event != stress::EVENT_NONE) {
      handleDetectorEvent(event);
    }
    statusPhase = detector.phase();
    statusSectionsDone = detector.baselineSectionsDone();
    statusGoodSections = detector.baselineGoodSections();
    reportSamplingProblems();
  }
}

// =============================================================================
//                     STARTING, STOPPING, STATUS, COMMANDS
// =============================================================================
void startEeg() {
  Serial.println("--------------- EEG STRESS DETECTOR ---------------");
  Serial.printf("[EEG] Model: trained on %s, labels: %s, made %s\n", M::TRAINED_ON, M::LABEL_RULE, M::MODEL_VERSION);
  Serial.printf("[EEG] Fp1 = A0, Fp2 = A1, %d samples/s. Gain %.0f x divider %.3f -> 1 uV = %.3f mV at the ADC.\n",
                SAMPLE_RATE_HZ, AMP_GAIN, DIVIDER_RATIO, TOTAL_GAIN / 1000.0f);

  fakeEeg.begin(SAMPLE_RATE_HZ, TOTAL_GAIN, randomGaussian);
  detector.countdownSeconds = COUNTDOWN_SECONDS;
  detector.baselineSections = BASELINE_SECONDS / SECTION_SECONDS;
  detector.predictionStepSamples = SAMPLE_RATE_HZ;  // one prediction per second
  detector.triggerAfter = TRIGGER_AFTER_PREDICTIONS;
  detector.begin(UV_PER_MV);
  useFakeSignal = START_WITH_FAKE_SIGNAL;

  analogReadResolution(12);
  analogSetAttenuation(ADC_11db);  // 0 - 3.1 V, for all pins (the mV calibration uses this setting)
  for (int ch = 0; ch < 2; ch++) {
    analogReadMilliVolts(CHANNEL_PINS[ch]);  // the first reading sets the pin up as an analog input
    if (!antiAlias[ch].configure(ADC_SAMPLE_RATE_HZ, 0.0f, ANTI_ALIAS_CUTOFF_HZ, ANTI_ALIAS_ORDER)) {
      haltWithError("ANTI_ALIAS_CUTOFF_HZ must be below half the ADC rate.");
    }
  }

  sampleQueue = xQueueCreate(SAMPLE_QUEUE_LENGTH, sizeof(Sample));
  stressLogQueue = xQueueCreate(STRESS_LOG_QUEUE_LENGTH, sizeof(StressLogEntry));
  if (sampleQueue == NULL || stressLogQueue == NULL) {
    haltWithError("Not enough memory for the EEG queues.");
  }
  if (xTaskCreatePinnedToCore(eegTask, "eegTask", 8192, NULL, EEG_TASK_PRIORITY, NULL, 1) != pdPASS ||
      xTaskCreatePinnedToCore(samplingTask, "samplingTask", 4096, NULL, SAMPLING_TASK_PRIORITY,
                              &samplingTaskHandle, 1) != pdPASS) {
    haltWithError("Could not start the EEG tasks.");
  }
  Serial.printf("[EEG] Signal: %s. Type fake + Enter for the fake signal (no amp boards needed).\n",
                useFakeSignal ? "FAKE" : "the A0/A1 pins");
  Serial.println("[EEG] Type selftest + Enter to check the stress math against Python.");
  Serial.println("---------------------------------------------------");

  // Start sampling last (the tasks above are waiting for samples).
  // Timer: counts 1,000,000 times per second; alarm every 500 counts = 2000 times per second
  const uint32_t TIMER_COUNTS_PER_SECOND = 1000000;
  sampleTimer = timerBegin(TIMER_COUNTS_PER_SECOND);
  if (sampleTimer == NULL) {
    haltWithError("Could not start the hardware timer for the EEG.");
  }
  timerAttachInterrupt(sampleTimer, &onSampleTimer);
  timerAlarm(sampleTimer, TIMER_COUNTS_PER_SECOND / ADC_SAMPLE_RATE_HZ, true, 0);
  eegStarted = true;
}

void stopEeg() {
  eegStopped = true;
}

void printEegHelp() {
  Serial.println("   selftest         check the board's stress math against Python's (test vector)");
  Serial.println("   rebaseline       record a new 60 s baseline (sit still, eyes open)");
  Serial.println("   fake             fake EEG on/off (also: fake on, fake off) - starts a new baseline");
  Serial.println("   fake_stress on   fake EEG becomes \"stressed\" (less alpha, more beta)");
  Serial.println("   fake_stress off  fake EEG relaxed again");
}

void printEegStatus() {
  if (!eegStarted) {
    Serial.println(" EEG            : not running");
    return;
  }
  const char *phases[] = {"idle", "countdown", "BASELINE", "LIVE"};
  uint8_t phase = statusPhase;
  Serial.printf(" EEG            : %s, signal %s, %d samples/s, gain %.0f\n", phases[phase < 4 ? phase : 0],
                signalName(signalCode()), SAMPLE_RATE_HZ, AMP_GAIN);
  if (phase == stress::PHASE_BASELINE) {
    Serial.printf(" Baseline       : %d of %d sections done, %d good\n", (int)statusSectionsDone,
                  BASELINE_SECONDS / SECTION_SECONDS, (int)statusGoodSections);
  } else if (phase == stress::PHASE_LIVE) {
    Serial.printf(" Baseline       : Fp1 %.3f %.3f %.3f | Fp2 %.3f %.3f %.3f (theta alpha beta)\n",
                  baselineMediansCopy[0], baselineMediansCopy[1], baselineMediansCopy[2], baselineMediansCopy[3],
                  baselineMediansCopy[4], baselineMediansCopy[5]);
    float p = statusLastProbability;
    if (p >= 0.0f) {
      Serial.printf(" Last prediction: p = %.2f, %d/%d high in a row\n", p, (int)statusInARow, TRIGGER_AFTER_PREDICTIONS);
    } else {
      char text[64];
      stress_dsp::describeQuality(statusLastQuality, text, sizeof(text));
      Serial.printf(" Last prediction: poor signal (%s)\n", text);
    }
  }
  Serial.printf(" Predictions    : %lu, poor signal %lu, EEG triggers sent %lu (not queued %lu), baselines started %lu\n",
                (unsigned long)predictionCount, (unsigned long)poorSignalCount, (unsigned long)triggersSent,
                (unsigned long)triggersNotQueued, (unsigned long)baselineAttempts);
  Serial.printf(" EEG problems   : %lu lost samples, %lu late ADC readings, %lu log lines dropped\n",
                (unsigned long)lostSamples, (unsigned long)lateTicks, (unsigned long)logEntriesDropped);
}

bool handleEegCommand(const String &command) {
  if (command == "selftest") {
    if (!eegStarted) {
      Serial.println("[SELFTEST] The EEG isn't running.");
    } else {
      selftestRequested = true;  // the EEG task runs it (it owns the stress math)
    }
  } else if (command == "rebaseline") {
    rebaselineRequested = true;
  } else if (command == "fake" || command == "fake on" || command == "fake off") {
    bool on = (command == "fake") ? !useFakeSignal : (command == "fake on");
    if (on != useFakeSignal) {
      useFakeSignal = on;
      rebaselineRequested = true;  // a different signal needs a new baseline
    }
    Serial.printf("[EEG] Fake signal %s. A new baseline starts.\n", on ? "ON (the pins are NOT read)" : "OFF (reading A0/A1)");
  } else if (command == "fake_stress on" || command == "fake_stress off") {
    fakeStress = (command == "fake_stress on");
    Serial.printf("[EEG] fake_stress %s%s\n", fakeStress ? "ON (less alpha, more beta)" : "OFF (relaxed)",
                  useFakeSignal ? "" : " - but the fake signal is OFF: type fake + Enter first");
  } else {
    return false;
  }
  return true;
}

// =============================================================================
//                     THE STRESS LOG (used by the camera task)
// =============================================================================
const char STRESS_LOG_HEADER[] =
    "ms,type,quality,quality_text,"
    "rel_Fp1_theta,rel_Fp1_alpha,rel_Fp1_beta,rel_Fp2_theta,rel_Fp2_alpha,rel_Fp2_beta,"
    "feat_Fp1_theta,feat_Fp1_alpha,feat_Fp1_beta,feat_Fp2_theta,feat_Fp2_alpha,feat_Fp2_beta,"
    "probability,in_a_row,trigger_sent,signal";

bool takeStressLogEntry(StressLogEntry &entry) {
  return stressLogQueue != NULL && xQueueReceive(stressLogQueue, &entry, 0) == pdTRUE;
}

// Adds text to the end of 'line', never going past 'size'
void appendText(char *line, size_t size, const char *text) {
  size_t used = strlen(line);
  if (used + 1 < size) {
    strncat(line, text, size - used - 1);
  }
}

// Adds ",<value>" (or just "," when the value is missing = NAN)
void appendNumber(char *line, size_t size, float value, int decimals) {
  char text[24] = ",";
  if (!isnan(value)) {
    snprintf(text, sizeof(text), ",%.*f", decimals, value);
  }
  appendText(line, size, text);
}

void formatStressLogLine(const StressLogEntry &e, char *line, size_t size) {
  static const char *TYPE_NAMES[] = {"baseline_section", "baseline_medians", "prediction", "poor_signal"};
  char quality[64];
  stress_dsp::describeQuality(e.quality, quality, sizeof(quality));
  if (e.type == STRESS_LOG_BASELINE_MEDIANS) {
    snprintf(quality, sizeof(quality), "-");
  }
  snprintf(line, size, "%lu,%s,%u,%s", (unsigned long)e.ms, e.type < 4 ? TYPE_NAMES[e.type] : "?",
           (unsigned)e.quality, quality);
  for (int i = 0; i < 6; i++) {
    appendNumber(line, size, e.relative[i], 6);
  }
  for (int i = 0; i < 6; i++) {
    appendNumber(line, size, e.features[i], 5);
  }
  appendNumber(line, size, e.probability, 4);
  char end[48];
  snprintf(end, sizeof(end), ",%u,%s,%s", (unsigned)e.inARow, e.triggerSent ? "yes" : "no", signalName(e.signal));
  appendText(line, size, end);
}
