// =============================================================================
// STAGE 7 - EEG STREAM FOR THE STRESS STUDY
// Seeed XIAO ESP32S3 Sense + two EEG amplifier boards
// (the camera, the SD card and WiFi are NOT used in this stage)
//
// What this program does:
//   - Samples two EEG channels exactly like Stage 6:
//         channel 1 = pin A0 (D0, GPIO 1) = electrode Fp1
//         channel 2 = pin A1 (D1, GPIO 2) = electrode Fp2
//     The ADC reads each channel 2000 times per second (hardware timer), a
//     digital anti-aliasing low-pass removes everything above 80 Hz, and every
//     8th value is kept: 250 samples per second per channel.
//   - Streams them to the laptop over USB, one line per sample:
//         sample_index,ch1_mV,ch2_mV          for example   1234,1672.41,1658.03
//     The values are mV at the ADC pin, with the DC level NOT removed.
//     sample_index starts at 0 at "start" and goes up by 1 every 4 ms. If a
//     sample is ever lost (on the board, or because the laptop wasn't reading),
//     its number is simply missing, so the laptop can see the gap.
//   - Every other line the board prints starts with "#" (messages, warnings),
//     except the answer to "info", which is one line of JSON starting with "{".
//     So a line that starts with a digit is always data.
//
// Commands (type them in the Serial Monitor, or the stress-task app sends them):
//   start              begin streaming (sample_index starts again at 0)
//   stop               stop streaming
//   info               one line of JSON: sample rate, pins, divider, gain, version ...
//   fake               switch the fake signal on/off (also: "fake on", "fake off")
//   fake_stress on     fake signal: less alpha, more beta (like stress)
//   fake_stress off    fake signal: back to relaxed
//   help               list the commands
//
// The FAKE signal is made in software instead of reading the pins, so the
// laptop app and the analysis can be tested without amp boards: 1/f
// background noise + an alpha rhythm (8.5 - 11.5 Hz) + some beta (15 - 25 Hz).
// "fake_stress on" halves the alpha and doubles the beta.
//
// To build this stage, platformio.ini must contain:
//     build_src_filter = +<stage7_eeg_stream/>
// =============================================================================

#include <Arduino.h>
#include <esp_arduino_version.h>
#include <esp_random.h>       // esp_random(): random numbers for the fake signal
#include <freertos/queue.h>   // FreeRTOS queues (sampling task -> loop)

// The Butterworth filter class from Stage 6 (used here for the anti-aliasing
// low-pass and to shape the fake EEG). It is included from the Stage 6 folder
// instead of copied, so both stages always use the same code.
#include "../stage6_eeg_test/bandpass_filter.h"

#if ESP_ARDUINO_VERSION_MAJOR < 3
#error "Stage 7 needs ESP32 Arduino core 3.x or newer (the hardware timer functions changed in 3.0)."
#endif

// ============================== SETTINGS =====================================
// These match Stage 6. If you change the hardware, change both stages.

const char *FIRMWARE_NAME    = "stage7_eeg_stream";
const char *FIRMWARE_VERSION = "1.0.0";

// ---- Pins and electrode names ----
const uint8_t EEG_CH1_PIN = A0;  // channel 1 = A0 = D0 = GPIO 1
const uint8_t EEG_CH2_PIN = A1;  // channel 2 = A1 = D1 = GPIO 2
const char *CH1_ELECTRODE = "Fp1";
const char *CH2_ELECTRODE = "Fp2";

// ---- Sampling (same as Stage 6) ----
const int SAMPLE_RATE_HZ = 250;           // samples per second per channel that are streamed
const int OVERSAMPLE_FACTOR = 8;          // the ADC runs 8x faster: 2000 readings/s per channel
const float ANTI_ALIAS_CUTOFF_HZ = 80.0;  // low-pass before keeping every 8th value
const int ANTI_ALIAS_ORDER = 8;
const int ADC_READS_PER_SAMPLE = 1;

// ---- Voltage divider + gain (same as Stage 6) ----
const float DIVIDER_R_TOP_OHMS    = 10000.0;  // amp output -> ADC pin
const float DIVIDER_R_BOTTOM_OHMS = 20000.0;  // ADC pin -> GND
const float DIVIDER_RATIO = DIVIDER_R_BOTTOM_OHMS / (DIVIDER_R_TOP_OHMS + DIVIDER_R_BOTTOM_OHMS);  // 0.667
const float AMP_GAIN = 1990.0;                // gain of one amp board ("Inst Amp Gain" pot!)
const float TOTAL_GAIN = AMP_GAIN * DIVIDER_RATIO;  // electrodes -> ADC pin
const float ADC_MAX_MV = 3100.0;              // top of the ADC range (ADC_11db on the ESP32-S3)

// ---- Fake signal (sizes at the ELECTRODES, in microvolts RMS) ----
const float FAKE_BACKGROUND_UV = 10.0;   // 1/f ("pink") background noise
const float FAKE_ALPHA_UV      = 8.0;    // alpha rhythm, 8.5 - 11.5 Hz (relaxed)
const float FAKE_BETA_UV       = 3.0;    // beta activity, 15 - 25 Hz (relaxed)
const float FAKE_STRESS_ALPHA_FACTOR = 0.5;  // fake_stress on: alpha x 0.5 (power x 0.25)
const float FAKE_STRESS_BETA_FACTOR  = 2.0;  // fake_stress on: beta x 2 (power x 4)
const float FAKE_ADC_NOISE_MV  = 1.0;    // the ADC's own noise, mV RMS at the pin
const float FAKE_DC_MV[2]      = {1670.0, 1655.0};  // steady level of each channel at the ADC pin

// ---- Other ----
const int SAMPLE_QUEUE_LENGTH = 500;       // samples that can wait for loop() (= 2 s)
const int SAMPLING_TASK_PRIORITY = 10;     // higher than loop() (priority 1)
const int SERIAL_TX_BUFFER_BYTES = 8192;   // room for ~1.5 s of data waiting to go to the laptop

// ============================ DERIVED NUMBERS ================================
const int CHANNEL_COUNT = 2;
const uint8_t CHANNEL_PINS[CHANNEL_COUNT] = {EEG_CH1_PIN, EEG_CH2_PIN};
const int ADC_SAMPLE_RATE_HZ = SAMPLE_RATE_HZ * OVERSAMPLE_FACTOR;  // 2000

static_assert(OVERSAMPLE_FACTOR >= 1 && OVERSAMPLE_FACTOR <= 32, "OVERSAMPLE_FACTOR must be 1 to 32");

// ============================== SAMPLES + QUEUE ==============================

// One sample = both channels, taken at the same moment
struct Sample {
  uint32_t number;          // 1, 2, 3 ... = timer ticks / OVERSAMPLE_FACTOR (so a lost sample leaves a gap)
  float mV[CHANNEL_COUNT];  // voltage at each ADC pin, mV (or the fake signal)
};

QueueHandle_t sampleQueue = NULL;        // samplingTask -> loop()
TaskHandle_t samplingTaskHandle = NULL;  // the timer interrupt wakes this task
hw_timer_t *sampleTimer = NULL;

// Shared between loop() and samplingTask ("volatile": one task writes, the other reads)
volatile bool useFakeSignal = false;
volatile bool fakeStress = false;
volatile uint32_t queueOverflows = 0;    // samples lost because the queue was full
volatile uint32_t lateTicks = 0;         // ADC timer ticks the sampling task was too late for

// The anti-aliasing low-pass filters, one per channel (only samplingTask uses them)
BandpassFilter antiAlias[CHANNEL_COUNT];

// ============================== LOOP() STATE =================================
bool streaming = false;          // true between "start" and "stop"
bool waitingForFirstSample = false;
uint32_t streamStartNumber = 0;  // Sample.number of the sample that gets sample_index 0
uint32_t notSentSamples = 0;     // samples skipped because the laptop wasn't reading

char commandText[48];            // the command being typed, until Enter
int commandLength = 0;

// =============================================================================
//                              FAKE EEG SIGNAL
// =============================================================================
// Real EEG looks like a mix of: slow random wandering that is bigger at low
// frequencies ("1/f" or "pink" noise), plus rhythms in certain bands. Here:
//   background = white noise through a pink-noise filter (Paul Kellet's method)
//   alpha      = white noise through a band-pass, 8.5 - 11.5 Hz. Filtered noise
//                naturally grows and fades in "bursts", like real alpha.
//   beta       = white noise through a band-pass, 15 - 25 Hz
// Each part is scaled so it has the RMS size set in the settings.

struct FakeChannel {
  float pink0 = 0, pink1 = 0, pink2 = 0;  // the pink-noise filter's memory
  BandpassFilter alphaShaper;
  BandpassFilter betaShaper;
};
FakeChannel fakeChannels[CHANNEL_COUNT];
float pinkScale = 1, alphaScale = 1, betaScale = 1;  // set by calibrateFakeSignal()
float alphaGain = 1, betaGain = 1;                   // move smoothly toward the stress targets

// A random number from a bell curve with average 0 and RMS 1 (Box-Muller method)
float randomGaussian() {
  float u1 = (esp_random() + 1.0f) / 4294967296.0f;  // 0 < u1 <= 1 (log(0) is undefined)
  float u2 = esp_random() / 4294967296.0f;
  return sqrtf(-2.0f * logf(u1)) * cosf((float)TWO_PI * u2);
}

// Pink (1/f) noise from white noise: three leaky averages of different speeds
// added together (Paul Kellet's "economy" pink-noise filter)
float pinkNoise(FakeChannel &c, float white) {
  c.pink0 = 0.99765f * c.pink0 + white * 0.0990460f;
  c.pink1 = 0.96300f * c.pink1 + white * 0.2965164f;
  c.pink2 = 0.57000f * c.pink2 + white * 1.0526913f;
  return c.pink0 + c.pink1 + c.pink2 + white * 0.1848f;
}

// Sets up the band-pass filters, then runs each part on white noise for a
// while and measures its RMS, so it can be scaled to exactly the wanted size.
void calibrateFakeSignal() {
  for (int ch = 0; ch < CHANNEL_COUNT; ch++) {
    fakeChannels[ch].alphaShaper.configure(SAMPLE_RATE_HZ, 8.5f, 11.5f, 2);
    fakeChannels[ch].betaShaper.configure(SAMPLE_RATE_HZ, 15.0f, 25.0f, 2);
  }
  const int N = 6000;   // 24 s of fake samples
  const int SKIP = 500; // let the filters settle first
  FakeChannel test;
  test.alphaShaper.configure(SAMPLE_RATE_HZ, 8.5f, 11.5f, 2);
  test.betaShaper.configure(SAMPLE_RATE_HZ, 15.0f, 25.0f, 2);
  double pinkSq = 0, alphaSq = 0, betaSq = 0;
  for (int i = 0; i < N; i++) {
    float p = pinkNoise(test, randomGaussian());
    float a = test.alphaShaper.process(randomGaussian());
    float b = test.betaShaper.process(randomGaussian());
    if (i >= SKIP) {
      pinkSq += p * p;
      alphaSq += a * a;
      betaSq += b * b;
    }
  }
  pinkScale  = 1.0f / sqrt(pinkSq / (N - SKIP));
  alphaScale = 1.0f / sqrt(alphaSq / (N - SKIP));
  betaScale  = 1.0f / sqrt(betaSq / (N - SKIP));
}

// Makes one fake sample of both channels (mV at the ADC pin, with DC level)
void makeFakeSample(Sample &sample) {
  // Move the alpha and beta sizes smoothly (about 0.2 s) toward the targets
  float alphaTarget = fakeStress ? FAKE_STRESS_ALPHA_FACTOR : 1.0f;
  float betaTarget = fakeStress ? FAKE_STRESS_BETA_FACTOR : 1.0f;
  alphaGain += 0.02f * (alphaTarget - alphaGain);
  betaGain += 0.02f * (betaTarget - betaGain);

  for (int ch = 0; ch < CHANNEL_COUNT; ch++) {
    FakeChannel &c = fakeChannels[ch];
    float uV = FAKE_BACKGROUND_UV * pinkScale * pinkNoise(c, randomGaussian()) +
               FAKE_ALPHA_UV * alphaGain * alphaScale * c.alphaShaper.process(randomGaussian()) +
               FAKE_BETA_UV * betaGain * betaScale * c.betaShaper.process(randomGaussian());
    float mV = FAKE_DC_MV[ch] + uV * TOTAL_GAIN / 1000.0f + FAKE_ADC_NOISE_MV * randomGaussian();
    sample.mV[ch] = constrain(mV, 0.0f, ADC_MAX_MV);  // the real ADC can't go outside its range either
  }
}

// =============================================================================
//                      SAMPLING (timer interrupt + task)
//                     (the same method as Stage 6, see there)
// =============================================================================

// The hardware timer calls this 2000 times per second. It only wakes samplingTask.
void ARDUINO_ISR_ATTR onSampleTimer() {
  BaseType_t higherPriorityTaskWoken = pdFALSE;
  vTaskNotifyGiveFromISR(samplingTaskHandle, &higherPriorityTaskWoken);
  portYIELD_FROM_ISR(higherPriorityTaskWoken);
}

float readPinMilliVolts(uint8_t pin) {
  uint32_t total = 0;
  for (int i = 0; i < ADC_READS_PER_SAMPLE; i++) {
    total += analogReadMilliVolts(pin);
  }
  return (float)total / ADC_READS_PER_SAMPLE;
}

// Wakes 2000 times per second: reads both pins and low-pass filters them.
// Every OVERSAMPLE_FACTOR-th timer tick it sends one Sample to loop().
void samplingTask(void *parameter) {
  uint32_t tickCount = 0;                    // timer ticks since start-up
  uint32_t nextOutputTick = OVERSAMPLE_FACTOR;
  float smoothedMv[CHANNEL_COUNT] = {0.0f, 0.0f};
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
      for (int ch = 0; ch < CHANNEL_COUNT; ch++) {
        float mV = readPinMilliVolts(CHANNEL_PINS[ch]);
        if (startFiltersAtSignal) {
          antiAlias[ch].settleAt(mV);  // start at the signal's level, not at 0 mV
        }
        smoothedMv[ch] = antiAlias[ch].process(mV);
      }
      startFiltersAtSignal = false;
    }

    // Keep one value every OVERSAMPLE_FACTOR ticks. The sample's number comes
    // from the TIMER, not from a counter, so if ticks were ever missed, a
    // number is skipped and the laptop sees the gap.
    if (tickCount < nextOutputTick) {
      continue;
    }
    Sample sample;
    sample.number = tickCount / OVERSAMPLE_FACTOR;
    nextOutputTick = (sample.number + 1) * OVERSAMPLE_FACTOR;
    if (fake) {
      makeFakeSample(sample);
    } else {
      for (int ch = 0; ch < CHANNEL_COUNT; ch++) {
        sample.mV[ch] = smoothedMv[ch];
      }
    }
    if (xQueueSend(sampleQueue, &sample, 0) != pdTRUE) {
      queueOverflows = queueOverflows + 1;  // loop() fell 2 s behind: this sample is lost
    }
  }
}

// =============================================================================
//                            START-UP STEPS
// =============================================================================

void haltWithError(const char *message) {
  while (true) {
    Serial.printf("# ERROR: %s Fix it, then press RESET.\n", message);
    delay(5000);
  }
}

void setupAdc() {
  analogReadResolution(12);
  analogSetAttenuation(ADC_11db);  // 0 - 3.1 V, for all pins (the mV calibration uses this setting)
  for (int ch = 0; ch < CHANNEL_COUNT; ch++) {
    readPinMilliVolts(CHANNEL_PINS[ch]);  // the first reading sets the pin up as an analog input
  }
}

void startSampling() {
  for (int ch = 0; ch < CHANNEL_COUNT; ch++) {
    int order = (OVERSAMPLE_FACTOR > 1) ? ANTI_ALIAS_ORDER : 0;
    if (!antiAlias[ch].configure(ADC_SAMPLE_RATE_HZ, 0.0f, ANTI_ALIAS_CUTOFF_HZ, order)) {
      haltWithError("ANTI_ALIAS_CUTOFF_HZ must be below half the ADC rate.");
    }
  }
  sampleQueue = xQueueCreate(SAMPLE_QUEUE_LENGTH, sizeof(Sample));
  if (sampleQueue == NULL) {
    haltWithError("Not enough memory for the sample queue.");
  }
  if (xTaskCreatePinnedToCore(samplingTask, "samplingTask", 4096, NULL, SAMPLING_TASK_PRIORITY,
                              &samplingTaskHandle, 1) != pdPASS) {
    haltWithError("Could not start the sampling task.");
  }
  // Timer: counts 1,000,000 times per second; alarm every 500 counts = 2000 times per second
  const uint32_t TIMER_COUNTS_PER_SECOND = 1000000;
  sampleTimer = timerBegin(TIMER_COUNTS_PER_SECOND);
  if (sampleTimer == NULL) {
    haltWithError("Could not start the hardware timer.");
  }
  timerAttachInterrupt(sampleTimer, &onSampleTimer);
  timerAlarm(sampleTimer, TIMER_COUNTS_PER_SECOND / ADC_SAMPLE_RATE_HZ, true, 0);
}

// =============================================================================
//                               COMMANDS
// =============================================================================

void printHelp() {
  Serial.println("# STAGE 7: EEG stream. Commands: start, stop, info, fake, fake on, fake off,");
  Serial.println("# fake_stress on, fake_stress off, help. Data lines: sample_index,ch1_mV,ch2_mV");
}

// One line of JSON with everything the laptop needs to know about the data
void printInfo() {
  Serial.printf("{\"firmware\":\"%s\",\"version\":\"%s\",\"sample_rate_hz\":%d,\"adc_rate_hz\":%d,"
                "\"anti_alias_hz\":%.0f,\"ch1_pin\":\"A0\",\"ch1_gpio\":%d,\"ch1_electrode\":\"%s\","
                "\"ch2_pin\":\"A1\",\"ch2_gpio\":%d,\"ch2_electrode\":\"%s\",\"units\":\"mV at the ADC pin, DC not removed\","
                "\"divider_ratio\":%.4f,\"amp_gain\":%.1f,\"total_gain\":%.2f,\"adc_max_mv\":%.0f,"
                "\"streaming\":%s,\"fake\":%s,\"fake_stress\":%s}\n",
                FIRMWARE_NAME, FIRMWARE_VERSION, SAMPLE_RATE_HZ, ADC_SAMPLE_RATE_HZ, ANTI_ALIAS_CUTOFF_HZ,
                (int)EEG_CH1_PIN, CH1_ELECTRODE, (int)EEG_CH2_PIN, CH2_ELECTRODE, DIVIDER_RATIO, AMP_GAIN,
                TOTAL_GAIN, ADC_MAX_MV, streaming ? "true" : "false", useFakeSignal ? "true" : "false",
                fakeStress ? "true" : "false");
}

void handleCommand(String command) {
  command.trim();
  command.toLowerCase();
  if (command.length() == 0) {
    return;
  }
  if (command == "start") {
    streaming = true;
    waitingForFirstSample = true;  // the next sample gets sample_index 0
    Serial.println("# streaming started (sample_index starts at 0)");
  } else if (command == "stop") {
    streaming = false;
    Serial.println("# streaming stopped");
  } else if (command == "info") {
    printInfo();
  } else if (command == "fake" || command == "fake on" || command == "fake off") {
    if (command == "fake") {
      useFakeSignal = !useFakeSignal;
    } else {
      useFakeSignal = (command == "fake on");
    }
    Serial.printf("# fake signal %s\n", useFakeSignal ? "ON (the pins are NOT read)" : "OFF (reading the pins)");
  } else if (command == "fake_stress on" || command == "fake_stress off") {
    fakeStress = (command == "fake_stress on");
    Serial.printf("# fake_stress %s\n", fakeStress ? "ON (less alpha, more beta)" : "OFF (relaxed)");
  } else if (command == "help") {
    printHelp();
  } else {
    Serial.printf("# ERROR: unknown command \"%s\" (type help)\n", command.c_str());
  }
}

// Collects typed characters until Enter, then runs the command
void readCommands() {
  while (Serial.available() > 0) {
    char c = Serial.read();
    if (c == '\n' || c == '\r') {
      commandText[commandLength] = '\0';
      commandLength = 0;
      handleCommand(String(commandText));
    } else if (commandLength < (int)sizeof(commandText) - 1) {
      commandText[commandLength++] = c;
    }
  }
}

// =============================================================================
//                               STREAMING
// =============================================================================

// Sends one data line. If the laptop isn't reading (the output buffer is
// full), the line is skipped instead of making loop() wait. Its sample_index
// is then missing on the laptop, which is how the laptop notices.
void sendSample(const Sample &sample) {
  if (waitingForFirstSample) {
    streamStartNumber = sample.number;
    waitingForFirstSample = false;
  }
  char line[48];
  int length = snprintf(line, sizeof(line), "%lu,%.2f,%.2f\n", (unsigned long)(sample.number - streamStartNumber),
                        sample.mV[0], sample.mV[1]);
  if (Serial.availableForWrite() < length) {
    notSentSamples++;
    return;
  }
  Serial.write((const uint8_t *)line, length);  // one write, so a line is never split
}

// Once per second: tell the laptop if samples were lost (lines starting with "#")
void reportProblems() {
  static unsigned long lastCheckMs = 0;
  static uint32_t lastOverflows = 0, lastNotSent = 0, lastLate = 0;
  if (millis() - lastCheckMs < 1000 || Serial.availableForWrite() < 200) {
    return;  // (no room in the output buffer: try again next time)
  }
  lastCheckMs = millis();
  uint32_t overflows = queueOverflows, late = lateTicks;
  if (overflows != lastOverflows) {
    Serial.printf("# WARNING: %lu sample(s) dropped: the sample queue was full\n",
                  (unsigned long)(overflows - lastOverflows));
    lastOverflows = overflows;
  }
  if (notSentSamples != lastNotSent) {
    Serial.printf("# WARNING: %lu sample(s) not sent: the laptop was not reading fast enough\n",
                  (unsigned long)(notSentSamples - lastNotSent));
    lastNotSent = notSentSamples;
  }
  if (late != lastLate) {
    Serial.printf("# WARNING: %lu ADC reading(s) late: the sampling task missed timer ticks\n",
                  (unsigned long)(late - lastLate));
    lastLate = late;
  }
}

// =============================================================================
//                               SETUP + LOOP
// =============================================================================
void setup() {
  // A bigger output buffer, so a short pause on the laptop's side doesn't lose
  // data. (The baud rate doesn't matter: the XIAO's USB port always runs at
  // full USB speed, far more than the ~6 KB/s this stream needs.)
  Serial.setTxBufferSize(SERIAL_TX_BUFFER_BYTES);
  Serial.begin(115200);
  unsigned long startMs = millis();
  while (!Serial && millis() - startMs < 3000) {
    delay(10);
  }

  calibrateFakeSignal();
  setupAdc();
  startSampling();

  printHelp();
  Serial.println("# ready - send \"start\" to begin streaming");
}

void loop() {
  readCommands();

  // Take every waiting sample out of the queue. Send it while streaming,
  // otherwise just throw it away (so the queue never fills up).
  Sample sample;
  if (xQueueReceive(sampleQueue, &sample, pdMS_TO_TICKS(10)) == pdTRUE) {
    do {
      if (streaming) {
        sendSample(sample);
      }
    } while (xQueueReceive(sampleQueue, &sample, 0) == pdTRUE);
  }

  reportProblems();
}
