// =============================================================================
// STAGE 6 - EEG AMPLIFIER TEST BENCH
// Seeed XIAO ESP32S3 Sense + two EEG amplifier boards
// (the camera, the SD card and WiFi are NOT used in this stage)
//
// What this program does:
//   - Reads two EEG channels:
//         channel 1 (CH1) = pin A0 (also labeled D0) = GPIO 1
//         channel 2 (CH2) = pin A1 (also labeled D1) = GPIO 2
//     A hardware timer sets the pace, so the readings are evenly spaced, no
//     matter how busy the rest of the program is.
//   - OVERSAMPLING (anti-aliasing): the ADC reads each channel 2000 times per
//     second, a sharp digital low-pass filter removes everything above 80 Hz,
//     and then only every 8th value is kept: 250 samples per second per
//     channel for everything else. This stops mains hum harmonics (180, 240,
//     300 Hz ...) from "folding" into the EEG band, which the amp board's
//     slow analog filter can't prevent (see OVERSAMPLE_FACTOR below).
//   - Shows the data in one of these output modes. Type the letter in the
//     Serial Monitor (or in Teleplot) and press Enter:
//       p = PLOT       both channels, for a serial plotter (Teleplot)
//       f = FREQUENCY  every 0.5 s: power in the delta/theta/alpha/beta/gamma
//                      bands, beta/alpha ratio, and the peak frequency
//       n = NOISE TEST record 10 s with the input held still, then print the
//                      RMS noise (at the ADC and referred to the electrodes)
//       x = STOP       no output. The program starts like this.
//   - g = use a FAKE signal made in software (a 10 Hz sine + random noise)
//         instead of the pins, to test the code without the amp boards.
//     s = switch the fake sine between 10 Hz and 20 Hz.
//     h = print the menu again.
//   - b <low Hz> <high Hz> <order> [notch Hz] = FILTER for plot mode, e.g.
//     "b 0.5 40 4 60" = band-pass 0.5 - 40 Hz, order 4, plus a 60 Hz notch
//     (order 0 = band-pass off; no 4th number or 0 = notch off). Plot mode
//     then sends the filtered signal too. The slider page
//     tools/stage6_live_plot.html sends this command for you (see the README).
//
// How the pieces talk to each other:
//
//   hardware timer         samplingTask (high priority)         loop()
//   --------------         ----------------------------         ------
//   an interrupt   ----->  wakes up, reads both pins,    ----->  takes the samples out of
//   every 0.5 ms   wakes   runs them through the anti-   QUEUE   the queue, then plots them,
//                  the     aliasing low-pass; every 8th          analyzes them (FFT), or
//                  task    time, puts one Sample in the          measures the noise
//                          queue (= every 4 ms)
//
// Why not read the pins inside the timer interrupt itself? An interrupt must
// finish in a few microseconds, and analogReadMilliVolts() is not allowed
// there. So the interrupt only wakes up samplingTask, which does the reading
// right away. Because it has a higher priority than loop(), it runs the moment
// it is woken, even while loop() is busy printing or doing an FFT.
//
// To build this stage, platformio.ini must contain:
//     build_src_filter = +<stage6_eeg_test/>
// =============================================================================

#include <Arduino.h>
#include <esp_arduino_version.h>  // tells us which version of the ESP32 Arduino core we have
#include <esp_random.h>           // esp_random(): random numbers for the fake signal's noise
#include <freertos/queue.h>       // FreeRTOS queues (FreeRTOS is the multitasking system on the ESP32)
#include <arduinoFFT.h>           // Fast Fourier Transform (downloaded by PlatformIO, see lib_deps)
#include <esp_sleep.h>            // deep sleep (for the sleep switch)
#include <driver/rtc_io.h>        // keeps the sleep switch's pull-up on during deep sleep
#include "bandpass_filter.h"      // our Butterworth band-pass filter (in this folder)
#include "notch_filter.h"         // our 60 Hz notch filter (in this folder)

// The hardware timer functions used below were changed in version 3.0 of the
// ESP32 Arduino core. Stop with a clear message on an older version.
#if ESP_ARDUINO_VERSION_MAJOR < 3
#error "Stage 6 needs ESP32 Arduino core 3.x or newer (the hardware timer functions changed in 3.0)."
#endif

// ============================== SETTINGS =====================================

// ---------------------------- Pins -------------------------------------------
// On the XIAO ESP32S3, A0 is the same pin as D0 (GPIO 1), and A1 is the same
// pin as D1 (GPIO 2). Both are on ADC1, which still works when WiFi is on.
const uint8_t EEG_CH1_PIN = A0;  // channel 1
const uint8_t EEG_CH2_PIN = A1;  // channel 2

// ---------------------------- Sampling ---------------------------------------
// Samples per second, per channel, that the rest of the program gets (plot,
// FFT, filters, noise test). The ADC itself runs OVERSAMPLE_FACTOR times faster.
const int SAMPLE_RATE_HZ = 250;

// How many quick ADC readings are averaged into each ADC reading. With
// oversampling, keep this at 1 (the anti-aliasing filter already averages).
const int ADC_READS_PER_SAMPLE = 1;

// ---------------------------- Oversampling (anti-aliasing) -------------------
// The ADC can only tell frequencies apart up to HALF its sampling rate. Above
// that, a frequency "folds" (aliases) down to a lower one: sampled 250 times
// per second, 240 Hz looks exactly like 10 Hz, and 180 Hz like 70 Hz. Mains
// hum has harmonics at 120, 180, 240, 300 Hz ..., and the amp board's analog
// filter only rolls off slowly (about 10 dB per decade), so they reach the ADC.
// Once folded into the EEG band, no filter can ever remove them.
//
// The fix, in software: read the ADC OVERSAMPLE_FACTOR times faster (here
// 2000 per second), so frequencies up to 1000 Hz arrive as themselves. A
// sharp digital low-pass (ANTI_ALIAS_CUTOFF_HZ, ANTI_ALIAS_ORDER) removes
// everything above 80 Hz, and then only every OVERSAMPLE_FACTOR-th value is
// kept, which gives the 250 samples per second used everywhere else. Only what
// is above 1000 Hz can still fold, and the hum has little up there.
//   8  -> ADC at 2000/s (safe default)      16 -> ADC at 4000/s (folding only above 2000 Hz)
//   1  -> off: the ADC runs at 250/s, like before
// The 'h' status shows "late" readings if the board can't keep up.
const int OVERSAMPLE_FACTOR = 8;
const float ANTI_ALIAS_CUTOFF_HZ = 80.0;  // keeps 0 - 60 Hz unchanged (the notch removes 60 Hz later)
const int ANTI_ALIAS_ORDER = 8;           // very steep: 240 Hz is shrunk about 10,000 times (-79 dB)

// --------------------- Voltage divider + gain --------------------------------
// Each amp board output goes through its own voltage divider before the pin:
//     amp output ---[ 10 kOhm ]---+--- A0 (or A1)
//                                 |
//                             [ 20 kOhm ]
//                                 |
//                                GND
// The pin sees  R_BOTTOM / (R_TOP + R_BOTTOM) = 20 / 30 = 0.667  of the amp
// output, so the amp's 2.5 V middle becomes ~1.67 V, safely inside the ADC range.
const float DIVIDER_R_TOP_OHMS    = 10000.0;  // from the amp output to the ADC pin
const float DIVIDER_R_BOTTOM_OHMS = 20000.0;  // from the ADC pin to GND
const float DIVIDER_RATIO = DIVIDER_R_BOTTOM_OHMS / (DIVIDER_R_TOP_OHMS + DIVIDER_R_BOTTOM_OHMS);

// Gain of ONE amp board (our design: 1990). If you measure the real gain of
// your board, put it here.
const float AMP_GAIN = 1990.0;

// Total analog gain from the electrodes to the ADC pin. Used to turn millivolts
// at the ADC into microvolts at the electrodes ("input-referred"):
//     uV at the electrodes = mV at the ADC x 1000 / TOTAL_GAIN
const float TOTAL_GAIN = AMP_GAIN * DIVIDER_RATIO;  // = 1990 x 0.667 = 1326.7

// ---------------------------- Plot mode (p) ----------------------------------
// true  = Teleplot format, one value per line:   >CH1_mV:<time in ms>:12.34
// false = Arduino IDE Serial Plotter format:     CH1_mV:12.34,CH2_mV:-5.67
const bool PLOT_FOR_TELEPLOT = true;

// Plot mode subtracts each channel's "DC average" (its slow, steady level of
// about 1670 mV) so only the EEG wiggles are left. The average follows
// roughly the last DC_AVERAGE_SECONDS of signal.
const float DC_AVERAGE_SECONDS = 2.0;

// ---------------------------- Filter (b) -------------------------------------
// A band-pass filter, plus an optional notch that removes 60 Hz mains hum.
// Only changes what plot mode sends: when a filter is on, plot mode sends the
// filtered signal as well (CH1_filt_mV, CH2_filt_mV). Frequency mode and the
// noise test always use the unfiltered signal. Change it while running with
//     b <low Hz> <high Hz> <order> [notch Hz]    e.g.  b 0.5 40 4 60
// (or the sliders on the page).
const float FILTER_START_LOW_HZ   = 0.5;
const float FILTER_START_HIGH_HZ  = 40.0;
const int   FILTER_START_ORDER    = 0;     // 0 = the band-pass is OFF at start-up
const float FILTER_START_NOTCH_HZ = 0.0;   // 0 = the notch is OFF at start-up (60 = on)
const float FILTER_MIN_LOW_HZ     = 0.1;   // the lowest low cutoff allowed
const float NOTCH_Q               = 10.0;  // notch width = notch Hz / Q (60 / 10 = 6 Hz wide)

// ---------------------------- Frequency mode (f) -----------------------------
const int FFT_WINDOW_MS = 2000;  // analyze the last 2 s of signal...
const int FFT_EVERY_MS  = 500;   // ...every 0.5 s

// The FFT needs a power of 2 (256, 512, 1024, ...) of points, at least as many
// as there are samples in the window (2 s x 250 = 500). The extra points are
// filled with zeros ("zero padding"), which doesn't change the band powers.
const int FFT_SIZE = 512;

// The EEG frequency bands. A frequency belongs to a band if  low <= f < high.
struct Band {
  const char *name;
  float lowHz;
  float highHz;
};
const Band BANDS[] = {
  {"delta",  0.5,  4.0},
  {"theta",  4.0,  8.0},
  {"alpha",  8.0, 12.0},
  {"beta",  12.0, 30.0},
  {"gamma", 30.0, 40.0},
};
const int BAND_COUNT = sizeof(BANDS) / sizeof(BANDS[0]);
const int ALPHA_BAND = 2;  // position of "alpha" in the list above (counting from 0)
const int BETA_BAND  = 3;  // position of "beta"

const float PEAK_MIN_HZ = 1.0;   // the peak frequency is searched between these two
const float PEAK_MAX_HZ = 40.0;

// ---------------------------- Signal checks (in f mode) ----------------------
const int   LINE_FREQ_HZ = 60;           // mains power frequency: 60 Hz in the US, 50 Hz in Europe
const float LINE_HALF_WIDTH_HZ = 2.0;    // "60 Hz noise" = power between 58 and 62 Hz
const float ADC_MAX_MV = 3100.0;         // top of the ADC range with ADC_11db (ESP32-S3)
const float ADC_LOW_RAIL_MV  = 100.0;    // a reading below this = stuck at the bottom (0 V)
const float ADC_HIGH_RAIL_MV = 3000.0;   // a reading above this = at the top of the ADC range
// Less AC signal than this (RMS, mV at the ADC) counts as a "flat line". Set it
// a little above the RMS that the noise test ('n') measures with the amp's
// inputs shorted together.
const float FLAT_RMS_MV = 3.0;

// ---------------------------- Noise test (n) ---------------------------------
const int NOISE_TEST_SECONDS = 10;

// ---------------------------- Fake signal (g, s) -----------------------------
// What the fake signal looks like AT THE ADC PIN, in mV. With TOTAL_GAIN =
// 1327, a 30 mV sine at the ADC is a 22.6 uV sine at the electrodes, about
// the size of a strong alpha rhythm.
const float FAKE_DC_MV            = 1670.0;  // the steady level, like the real boards
const float FAKE_CH1_AMPLITUDE_MV = 30.0;    // sine size on channel 1
const float FAKE_CH2_AMPLITUDE_MV = 15.0;    // half the size on channel 2, so you can tell them apart
const float FAKE_NOISE_RMS_MV     = 5.0;     // random noise added to each channel
const float FAKE_FREQ_1_HZ        = 10.0;    // the fake sine starts at this frequency...
const float FAKE_FREQ_2_HZ        = 20.0;    // ...and 's' switches it to this one (and back)

// ---------------------------- Sleep switch (charge only) ---------------------
// A toggle switch between SLEEP_SWITCH_PIN and GND puts the board into DEEP
// SLEEP: the program stops and the chip uses almost no power. A battery on
// the XIAO's BAT pads still charges from USB-C, because the charger chip does
// that by itself. Open the switch again and the program starts from the beginning.
//   switch open   -> pin reads HIGH (internal pull-up) -> program RUNS
//   switch closed -> pin reads LOW  (connected to GND) -> DEEP SLEEP
// With no switch wired, the pin stays HIGH, so the program simply runs.
// D3 = GPIO 4. Only GPIO 0 - 21 can wake the ESP32-S3, so D6/D7 can't be used.
const bool USE_SLEEP_SWITCH = true;
const uint8_t SLEEP_SWITCH_PIN = D3;
const unsigned long SLEEP_SWITCH_DEBOUNCE_MS = 200;  // must stay closed this long (ignores switch bounce)

// ---------------------------- Other ------------------------------------------
// The output mode right after start-up. MODE_QUIET keeps the menu on screen.
// (Change it to MODE_PLOT to start plotting without typing anything.)
enum OutputMode : uint8_t {
  MODE_QUIET,       // x: nothing is printed
  MODE_PLOT,        // p
  MODE_FREQUENCY,   // f
  MODE_NOISE_TEST,  // n
};
const OutputMode STARTUP_MODE = MODE_QUIET;

const int SAMPLE_QUEUE_LENGTH = 500;          // samples that can wait for loop() (= 2 s)
const int SAMPLING_TASK_PRIORITY = 10;        // higher than loop() (priority 1)
const unsigned long QUIET_REMINDER_MS = 15000;  // in quiet mode, remind the commands this often

// ============================ DERIVED NUMBERS ================================
// Calculated from the settings above. You don't need to change these.
const int CHANNEL_COUNT = 2;
const uint8_t CHANNEL_PINS[CHANNEL_COUNT] = {EEG_CH1_PIN, EEG_CH2_PIN};
const char *const CHANNEL_NAMES[CHANNEL_COUNT] = {"CH1", "CH2"};
const char *const CHANNEL_PIN_NAMES[CHANNEL_COUNT] = {"A0", "A1"};

const int ADC_SAMPLE_RATE_HZ = SAMPLE_RATE_HZ * OVERSAMPLE_FACTOR;          // 2000 ADC readings/s per channel
const int WINDOW_SAMPLES     = SAMPLE_RATE_HZ * FFT_WINDOW_MS / 1000;       // 500 samples = 2 s
const int HOP_SAMPLES        = SAMPLE_RATE_HZ * FFT_EVERY_MS / 1000;        // 125 samples = 0.5 s
const int NOISE_TEST_SAMPLES = SAMPLE_RATE_HZ * NOISE_TEST_SECONDS;         // 2500 samples = 10 s
const float FFT_BIN_HZ       = (float)SAMPLE_RATE_HZ / FFT_SIZE;            // 0.49 Hz between FFT points

// Checks that run while compiling. If one fails, the build stops with the message.
static_assert((FFT_SIZE & (FFT_SIZE - 1)) == 0, "FFT_SIZE must be a power of 2 (256, 512, 1024, ...)");
static_assert(FFT_SIZE >= WINDOW_SAMPLES, "FFT_SIZE must be at least SAMPLE_RATE_HZ x FFT_WINDOW_MS / 1000");
static_assert(SAMPLE_RATE_HZ > 2 * (LINE_FREQ_HZ + 2),
              "SAMPLE_RATE_HZ must be more than twice LINE_FREQ_HZ, or 60 Hz noise can't be measured");
static_assert(ADC_READS_PER_SAMPLE >= 1, "ADC_READS_PER_SAMPLE must be 1 or more");
static_assert(OVERSAMPLE_FACTOR >= 1 && OVERSAMPLE_FACTOR <= 32, "OVERSAMPLE_FACTOR must be 1 to 32");

// ============================== SAMPLES + QUEUE ==============================

// One sample = one reading of both channels, taken at the same timer tick
struct Sample {
  uint32_t tick;            // which ADC timer tick it was taken at (/ ADC_SAMPLE_RATE_HZ = its time in s)
  float mV[CHANNEL_COUNT];  // voltage at each ADC pin, in millivolts. mV[0] = CH1, mV[1] = CH2
  bool fake;                // true if the fake-signal generator made it
};

QueueHandle_t sampleQueue = NULL;          // samplingTask -> loop()
TaskHandle_t samplingTaskHandle = NULL;    // the timer interrupt wakes this task
hw_timer_t *sampleTimer = NULL;            // the hardware timer
unsigned long timerStartMs = 0;            // when sampling started (for the measured rate)

// Shared between loop() and samplingTask. "volatile" because one task writes
// them and another reads them.
volatile bool useFakeSignal = false;              // set by 'g'
volatile float fakeFrequencyHz = FAKE_FREQ_1_HZ;  // set by 's'
volatile uint32_t samplesTaken = 0;               // samples made since start-up
volatile uint32_t droppedSamples = 0;             // samples lost because the queue was full
volatile uint32_t lateSamples = 0;                // ADC timer ticks samplingTask was too late for

// The anti-aliasing low-pass filters, one per channel, running at the full ADC
// rate. Only samplingTask uses them.
BandpassFilter antiAlias[CHANNEL_COUNT];

// ============================== LOOP() STATE =================================
// Everything below is only used by loop() (and the functions it calls).

OutputMode outputMode = MODE_QUIET;
bool anyCommandTyped = false;      // false until the first command letter is typed
bool anySampleYet = false;         // false until the first sample arrives
bool lastSampleWasFake = false;    // to notice when 'g' switches real <-> fake
bool fakeAtSecondFrequency = false;

// Plot mode: the DC average of each channel
float dcAverageMv[CHANNEL_COUNT];
bool dcAverageStarted = false;

// The band-pass filter, one per channel. Its input is the signal minus a fixed
// offset (the first reading after the filter starts), so the filter doesn't
// begin with a big 1670 mV jump. The filter's high-pass removes the rest.
BandpassFilter bandpass[CHANNEL_COUNT];
NotchFilter notch[CHANNEL_COUNT];
float filterOffsetMv[CHANNEL_COUNT];
bool filterOffsetSet = false;
float filteredMv[CHANNEL_COUNT] = {0.0f, 0.0f};  // the latest filtered value of each channel

// The 'b' command has numbers after it ("b 1 40 4" + Enter). While they arrive,
// the characters are collected here instead of being treated as commands.
bool readingFilterCommand = false;
char filterCommandText[48];
int filterCommandLength = 0;
unsigned long lastFilterCharMs = 0;

// Plot points not sent because the laptop wasn't reading (see printPlotLine)
uint32_t plotPointsSkipped = 0;

// The last 2 s of each channel, in a ring buffer (the newest sample overwrites
// the oldest one). The frequency mode analyzes this.
float history[CHANNEL_COUNT][WINDOW_SAMPLES];
int historyNext = 0;    // where the NEXT sample goes (once full, this is also the oldest sample)
int historyCount = 0;   // how many samples are stored so far (0 .. WINDOW_SAMPLES)
int samplesSinceLastFft = 0;

// The FFT works in place on these two arrays: the real and imaginary parts of
// each point. Before: the signal. After: the size of each frequency.
float fftReal[FFT_SIZE];
float fftImag[FFT_SIZE];
ArduinoFFT<float> fft(fftReal, fftImag, FFT_SIZE, SAMPLE_RATE_HZ);

// Noise test: running totals for each channel (no need to store all samples)
struct NoiseTotals {
  double sum;         // sum of all readings (mV)
  double sumSquares;  // sum of all readings squared (mV^2)
  float minMv;        // lowest reading
  float maxMv;        // highest reading
};
NoiseTotals noiseTotals[CHANNEL_COUNT];
int noiseSamplesCollected = 0;

// =============================================================================
//                              HELPER FUNCTIONS
// =============================================================================

// Stops the program forever, repeating the message every 5 s (so you still see
// it if you open the Serial Monitor late).
void haltWithError(const String &message) {
  while (true) {
    Serial.println();
    Serial.println("!!! STOPPED: " + message);
    Serial.println("!!! Fix the problem, then press the RESET button on the XIAO.");
    delay(5000);
  }
}

// mV at the ADC pin -> uV at the electrodes
float adcMvToInputUv(float adcMv) {
  return adcMv * 1000.0f / TOTAL_GAIN;
}

// A short description of the signal source, e.g. "FAKE 10 Hz sine + noise"
String sourceDescription() {
  if (useFakeSignal) {
    return "FAKE " + String(fakeFrequencyHz, 0) + " Hz sine + noise";
  }
  return "REAL (pins A0 + A1)";
}

// What a steady voltage on a pin probably means
const char *levelHint(float mV) {
  if (mV <= ADC_LOW_RAIL_MV) {
    return "about 0 V: amp output not connected, amp not powered, or saturated low";
  }
  if (mV >= ADC_HIGH_RAIL_MV) {
    return "TOP of the ADC range: saturated high, or the divider is missing";
  }
  return "inside the ADC range (with the amp boards connected, expect about 1670 mV)";
}

// =============================================================================
//                      SAMPLING (timer interrupt + task)
// =============================================================================

// THE TIMER INTERRUPT. The hardware timer calls this ADC_SAMPLE_RATE_HZ times
// per second (every 0.5 ms). It only "notifies" (wakes up) samplingTask,
// which does the actual reading.
// ARDUINO_ISR_ATTR keeps this function in fast memory, as interrupts need.
void ARDUINO_ISR_ATTR onSampleTimer() {
  BaseType_t higherPriorityTaskWoken = pdFALSE;
  vTaskNotifyGiveFromISR(samplingTaskHandle, &higherPriorityTaskWoken);
  // If samplingTask should run before whatever was running, switch to it now
  // (instead of at the next 1 ms tick of the task scheduler).
  portYIELD_FROM_ISR(higherPriorityTaskWoken);
}

// Reads one pin, in millivolts. analogReadMilliVolts() uses the chip's
// factory calibration, so the result is a real voltage (whole mV only).
float readPinMilliVolts(uint8_t pin) {
  uint32_t total = 0;
  for (int i = 0; i < ADC_READS_PER_SAMPLE; i++) {
    total += analogReadMilliVolts(pin);
  }
  return (float)total / ADC_READS_PER_SAMPLE;  // the average of the readings
}

// A random number from a "bell curve" (normal distribution) with an average
// of 0 and an RMS of 1. This is the Box-Muller method: two random numbers
// between 0 and 1 go in, one bell-curve random number comes out.
float randomGaussian() {
  float u1 = (esp_random() + 1.0f) / 4294967296.0f;  // between 0 and 1, never exactly 0 (log(0) is undefined)
  float u2 = esp_random() / 4294967296.0f;           // between 0 and 1
  return sqrtf(-2.0f * logf(u1)) * cosf((float)TWO_PI * u2);
}

// Makes one fake sample: steady level + sine wave + random noise, like an amp
// board would deliver to the ADC pin.
void makeFakeSample(Sample &sample) {
  // "phase" = where we are in the sine wave, from 0 to 2 pi. Each sample moves
  // it forward by one sample's worth. Changing the frequency ('s') only changes
  // the step size, so the wave continues smoothly without a jump.
  static float phase = 0.0f;
  phase += (float)TWO_PI * fakeFrequencyHz / SAMPLE_RATE_HZ;
  if (phase >= (float)TWO_PI) {
    phase -= (float)TWO_PI;
  }
  float wave = sinf(phase);  // -1 .. +1

  const float amplitudes[CHANNEL_COUNT] = {FAKE_CH1_AMPLITUDE_MV, FAKE_CH2_AMPLITUDE_MV};
  for (int ch = 0; ch < CHANNEL_COUNT; ch++) {
    float mV = FAKE_DC_MV + amplitudes[ch] * wave + FAKE_NOISE_RMS_MV * randomGaussian();
    sample.mV[ch] = constrain(mV, 0.0f, ADC_MAX_MV);  // the real ADC can't go outside its range either
  }
}

// THE SAMPLING TASK. Runs forever: sleeps until the timer interrupt wakes it,
// reads both channels and runs them through the anti-aliasing low-pass. Every
// OVERSAMPLE_FACTOR-th time, it puts one Sample in the queue for loop().
void samplingTask(void *parameter) {
  uint32_t tickCount = 0;                         // ADC timer ticks since sampling started
  int readingsUntilNextSample = OVERSAMPLE_FACTOR;
  float smoothedMv[CHANNEL_COUNT] = {0.0f, 0.0f};  // the anti-aliasing filters' latest outputs
  bool startFiltersAtSignal = true;               // set the filters to the first reading's level

  while (true) {
    // Sleep until the timer interrupt notifies us. The answer is how many
    // notifications (timer ticks) arrived since last time: normally 1. More
    // than 1 means we were too late for some ticks (counted as "late").
    uint32_t ticks = ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    if (ticks > 1) {
      lateSamples = lateSamples + (ticks - 1);
    }
    tickCount += ticks;

    bool fake = useFakeSignal;
    if (fake) {
      startFiltersAtSignal = true;  // when the real signal comes back, start from its level
    } else {
      // Read both channels at the full ADC rate and low-pass them
      for (int ch = 0; ch < CHANNEL_COUNT; ch++) {
        float mV = readPinMilliVolts(CHANNEL_PINS[ch]);
        if (startFiltersAtSignal) {
          antiAlias[ch].settleAt(mV);  // otherwise the output would slowly rise from 0 mV
        }
        smoothedMv[ch] = antiAlias[ch].process(mV);
      }
      startFiltersAtSignal = false;
    }

    // Keep only every OVERSAMPLE_FACTOR-th value ("decimation"). The low-pass
    // above has already removed everything that could fold into the band.
    readingsUntilNextSample--;
    if (readingsUntilNextSample > 0) {
      continue;
    }
    readingsUntilNextSample = OVERSAMPLE_FACTOR;

    Sample sample;
    sample.tick = tickCount;
    sample.fake = fake;
    if (fake) {
      makeFakeSample(sample);  // made directly at 250/s (it has nothing that could fold)
    } else {
      for (int ch = 0; ch < CHANNEL_COUNT; ch++) {
        sample.mV[ch] = smoothedMv[ch];
      }
    }
    samplesTaken = samplesTaken + 1;

    // Last argument 0 = "don't wait": if loop() has fallen 2 s behind and the
    // queue is full, drop this sample (and count it) instead of getting stuck.
    if (xQueueSend(sampleQueue, &sample, 0) != pdTRUE) {
      droppedSamples = droppedSamples + 1;
    }
  }
}

// =============================================================================
//                    SLEEP SWITCH (deep sleep while charging)
// =============================================================================

bool sleepSwitchIsOn() {
  return USE_SLEEP_SWITCH && digitalRead(SLEEP_SWITCH_PIN) == LOW;  // LOW = closed to GND
}

// Stops everything and goes into deep sleep. Never returns: when the switch is
// opened, the chip wakes up and the program starts again from setup().
void goToDeepSleep() {
  Serial.println();
  Serial.println("[SLEEP] Sleep switch is ON: going into deep sleep. The program stops; a battery still");
  Serial.println("[SLEEP] charges from USB-C. Open the switch to start again. (The USB serial port");
  Serial.println("[SLEEP] disappears while the board sleeps, so open the switch before uploading.)");
  Serial.flush();  // wait until the message has been sent
  delay(100);
  if (sampleTimer != NULL) {
    timerStop(sampleTimer);  // no more ADC readings
  }

  // Wake up when the pin goes HIGH (switch opened). The pin's pull-up must stay
  // on during sleep, otherwise an open switch would leave the pin floating.
  esp_sleep_enable_ext0_wakeup((gpio_num_t)SLEEP_SWITCH_PIN, 1);
  rtc_gpio_pullup_en((gpio_num_t)SLEEP_SWITCH_PIN);
  rtc_gpio_pulldown_dis((gpio_num_t)SLEEP_SWITCH_PIN);
  esp_deep_sleep_start();
}

// Called from loop(): goes to sleep once the switch has been closed for 200 ms
void checkSleepSwitch() {
  static bool wasOn = false;
  static unsigned long onSinceMs = 0;
  if (!sleepSwitchIsOn()) {
    wasOn = false;
    return;
  }
  if (!wasOn) {
    wasOn = true;
    onSinceMs = millis();
  } else if (millis() - onSinceMs >= SLEEP_SWITCH_DEBOUNCE_MS) {
    goToDeepSleep();
  }
}

// =============================================================================
//                              START-UP STEPS
// =============================================================================

// Sets the ADC up for 0 - 3.1 V, then reads each pin once.
void setupAdc() {
  Serial.println("[ADC] Step 1: Setting up the ADC (12 bits, 0 - 3.1 V range)...");
  analogReadResolution(12);  // 12 bits = readings from 0 to 4095 (analogReadMilliVolts converts them to mV)

  // "Attenuation" scales the pin voltage down inside the chip so a bigger
  // range fits. ADC_11db is the biggest setting: about 0 - 3100 mV on the
  // ESP32-S3. We set it for ALL pins (analogSetAttenuation) rather than per pin,
  // because the millivolt calibration uses this all-pins setting.
  analogSetAttenuation(ADC_11db);

  // The first reading of each pin also sets that pin up as an analog input.
  for (int ch = 0; ch < CHANNEL_COUNT; ch++) {
    float mV = readPinMilliVolts(CHANNEL_PINS[ch]);
    Serial.printf("[ADC]   %s (%s, GPIO %d) reads %4.0f mV: %s\n", CHANNEL_NAMES[ch], CHANNEL_PIN_NAMES[ch],
                  (int)CHANNEL_PINS[ch], mV, levelHint(mV));
  }

  // How long does one reading take? With oversampling, both channels are read
  // ADC_SAMPLE_RATE_HZ times per second, so this tells how busy that keeps the CPU.
  const int TIMING_READS = 200;
  unsigned long startUs = micros();
  for (int i = 0; i < TIMING_READS; i++) {
    readPinMilliVolts(CHANNEL_PINS[i % CHANNEL_COUNT]);
  }
  float readUs = (micros() - startUs) / (float)TIMING_READS;
  float busyPercent = readUs * CHANNEL_COUNT * ADC_SAMPLE_RATE_HZ / 10000.0f;  // % of one CPU core
  Serial.printf("[ADC]   One reading takes about %.1f us. Reading both channels %d times/s keeps one CPU core "
                "about %.0f%% busy.\n", readUs, ADC_SAMPLE_RATE_HZ, busyPercent);
  if (busyPercent > 60.0f) {
    Serial.println("[ADC]   WARNING: that's a lot. If 'h' shows late readings, lower OVERSAMPLE_FACTOR.");
  }
}

// Creates the queue and the sampling task, then starts the hardware timer.
void startSampling() {
  // The anti-aliasing low-pass filters (low cutoff 0 = low-pass only). With
  // OVERSAMPLE_FACTOR 1 there is nothing to protect, so they are left off.
  int antiAliasOrder = (OVERSAMPLE_FACTOR > 1) ? ANTI_ALIAS_ORDER : 0;
  for (int ch = 0; ch < CHANNEL_COUNT; ch++) {
    if (!antiAlias[ch].configure(ADC_SAMPLE_RATE_HZ, 0.0f, ANTI_ALIAS_CUTOFF_HZ, antiAliasOrder)) {
      haltWithError("ANTI_ALIAS_CUTOFF_HZ must be below half of the ADC rate, and ANTI_ALIAS_ORDER 1 to 8.");
    }
  }
  if (antiAliasOrder > 0) {
    Serial.printf("[ADC] Oversampling x%d: the ADC runs at %d/s per channel, a %.0f Hz low-pass (order %d) "
                  "removes what could fold, then every %dth value is kept -> %d samples/s.\n",
                  OVERSAMPLE_FACTOR, ADC_SAMPLE_RATE_HZ, ANTI_ALIAS_CUTOFF_HZ, ANTI_ALIAS_ORDER,
                  OVERSAMPLE_FACTOR, SAMPLE_RATE_HZ);
  } else {
    Serial.printf("[ADC] Oversampling OFF: the ADC runs at %d/s. Hum above %d Hz will fold into the EEG band.\n",
                  SAMPLE_RATE_HZ, SAMPLE_RATE_HZ / 2);
  }

  Serial.println("[TASK] Step 2: Creating the sample queue and the sampling task...");
  sampleQueue = xQueueCreate(SAMPLE_QUEUE_LENGTH, sizeof(Sample));
  if (sampleQueue == NULL) {
    haltWithError("xQueueCreate() failed - not enough memory for the sample queue.");
  }

  //   samplingTask           = the function to run
  //   4096                   = stack size in bytes
  //   SAMPLING_TASK_PRIORITY = higher than loop() (1), so loop() never delays a sample
  //   &samplingTaskHandle    = the timer interrupt uses this to wake the task
  //   core 1                 = the same core as loop()
  BaseType_t created = xTaskCreatePinnedToCore(samplingTask, "samplingTask", 4096, NULL,
                                               SAMPLING_TASK_PRIORITY, &samplingTaskHandle, 1);
  if (created != pdPASS) {
    haltWithError("xTaskCreatePinnedToCore() failed - could not start the sampling task.");
  }

  Serial.println("[TIMER] Step 3: Starting the hardware timer...");
  // The timer counts 1,000,000 times per second (once per microsecond). Its
  // "alarm" goes off every 500 counts = 0.5 ms = 2000 times per second (the
  // ADC rate; with OVERSAMPLE_FACTOR 1 it is every 4 ms = 250 times per second).
  const uint32_t TIMER_COUNTS_PER_SECOND = 1000000;
  const uint32_t countsPerSample = (TIMER_COUNTS_PER_SECOND + ADC_SAMPLE_RATE_HZ / 2) / ADC_SAMPLE_RATE_HZ;  // rounded

  sampleTimer = timerBegin(TIMER_COUNTS_PER_SECOND);
  if (sampleTimer == NULL) {
    haltWithError("timerBegin() failed - could not start the hardware timer.");
  }
  timerAttachInterrupt(sampleTimer, &onSampleTimer);  // call onSampleTimer() at every alarm
  timerAlarm(sampleTimer, countsPerSample, true, 0);  // true = repeat forever, 0 = no limit on repeats
  timerStartMs = millis();

  Serial.printf("[TIMER] OK: one ADC reading every %lu us = %.2f readings/s per channel.\n",
                (unsigned long)countsPerSample, (float)TIMER_COUNTS_PER_SECOND / countsPerSample);
}

// =============================================================================
//                       MENU + STATUS (h, and at start-up)
// =============================================================================
String filterDescription();  // further down, in the FILTER section

void printHelp() {
  float secondsRunning = (millis() - timerStartMs) / 1000.0f;

  Serial.println();
  Serial.println("==================================================================");
  Serial.println(" STAGE 6: EEG AMPLIFIER TEST BENCH");
  Serial.println("==================================================================");
  Serial.printf(" Channels      : CH1 = A0 (GPIO %d), CH2 = A1 (GPIO %d)\n", (int)EEG_CH1_PIN, (int)EEG_CH2_PIN);
  if (OVERSAMPLE_FACTOR > 1) {
    Serial.printf(" Sampling      : ADC %d/s -> %.0f Hz anti-aliasing low-pass -> every %dth kept = %d samples/s\n",
                  ADC_SAMPLE_RATE_HZ, ANTI_ALIAS_CUTOFF_HZ, OVERSAMPLE_FACTOR, SAMPLE_RATE_HZ);
  } else {
    Serial.printf(" Sampling      : %d samples/s per channel (no oversampling)\n", SAMPLE_RATE_HZ);
  }
  Serial.printf(" Gain          : total %.1f = amp %.0f x divider %.3f (%.0fk top / %.0fk bottom)\n", TOTAL_GAIN,
                AMP_GAIN, DIVIDER_RATIO, DIVIDER_R_TOP_OHMS / 1000, DIVIDER_R_BOTTOM_OHMS / 1000);
  Serial.printf(" Signal source : %s\n", sourceDescription().c_str());
  if (dcAverageStarted) {
    Serial.printf(" Levels now    : CH1 %.0f mV, CH2 %.0f mV at the ADC pins\n", dcAverageMv[0], dcAverageMv[1]);
  }
  if (secondsRunning >= 1.0f) {
    Serial.printf(" Measured rate : %.1f samples/s, %lu dropped, %lu late\n", samplesTaken / secondsRunning,
                  (unsigned long)droppedSamples, (unsigned long)lateSamples);
  } else {
    Serial.println(" Measured rate : (just started - type h again in a few seconds to see it)");
  }
  Serial.printf(" Filter        : %s%s\n", filterDescription().c_str(),
                (bandpass[0].isOn() || notch[0].isOn()) ? " (plot mode only)" : "");
  if (USE_SLEEP_SWITCH) {
    Serial.printf(" Sleep switch  : D3 (GPIO %d) - open = run, closed to GND = deep sleep (charge only)\n",
                  (int)SLEEP_SWITCH_PIN);
  }
  if (plotPointsSkipped > 0) {
    Serial.printf(" Plot points   : %lu skipped because the laptop wasn't reading\n",
                  (unsigned long)plotPointsSkipped);
  }
  Serial.println("------------------------------------------------------------------");
  Serial.println(" Type a letter and press Enter:");
  Serial.println("   p = PLOT mode       both channels for a serial plotter (DC removed, mV)");
  Serial.printf("   f = FREQUENCY mode  band powers + peak frequency every %.1f s\n", FFT_EVERY_MS / 1000.0f);
  Serial.printf("   n = NOISE TEST      record %d s, then print the RMS noise\n", NOISE_TEST_SECONDS);
  Serial.println("   x = STOP            stop the output");
  Serial.printf("   g = FAKE SIGNAL     on/off: a %.0f Hz sine + noise instead of the pins\n", FAKE_FREQ_1_HZ);
  Serial.printf("   s = FAKE FREQUENCY  switch the fake sine between %.0f Hz and %.0f Hz\n", FAKE_FREQ_1_HZ,
                FAKE_FREQ_2_HZ);
  Serial.println("   h = HELP            show this menu again");
  Serial.println("   b = FILTER          b <low Hz> <high Hz> <order> [notch Hz], e.g. b 0.5 40 4 60");
  Serial.println("==================================================================");
  Serial.println();
}

// =============================================================================
//                          PLOT MODE (p) + DC AVERAGE
// =============================================================================

// Keeps a running average of each channel (its DC level). Every new sample
// moves the average a small step (1/500 of the way) toward itself, so the
// average follows the slow drift but ignores the fast EEG wiggles. This
// works like a very gentle high-pass filter (corner at about 0.08 Hz).
void updateDcAverage(const Sample &sample) {
  const float STEP = 1.0f / (DC_AVERAGE_SECONDS * SAMPLE_RATE_HZ);
  for (int ch = 0; ch < CHANNEL_COUNT; ch++) {
    if (!dcAverageStarted) {
      dcAverageMv[ch] = sample.mV[ch];  // start from the first sample, so there is no slow start-up
    } else {
      dcAverageMv[ch] += STEP * (sample.mV[ch] - dcAverageMv[ch]);
    }
  }
  dcAverageStarted = true;
}

// Prints one sample for the plotter: each channel minus its DC average, in mV,
// and, when the band-pass filter is on, the filtered value of each channel.
void printPlotLine(const Sample &sample) {
  // If the laptop isn't reading (Serial Monitor / Teleplot / the page closed),
  // the output buffer fills up, and printing would make loop() wait up to 2 s
  // for each line, so new samples would be lost. Instead, skip this plot point.
  const int MOST_BYTES_PER_PLOT_POINT = 160;
  if (Serial.availableForWrite() < MOST_BYTES_PER_PLOT_POINT) {
    plotPointsSkipped++;
    return;
  }

  float ch1 = sample.mV[0] - dcAverageMv[0];
  float ch2 = sample.mV[1] - dcAverageMv[1];
  bool filterOn = bandpass[0].isOn() || notch[0].isOn();

  if (PLOT_FOR_TELEPLOT) {
    // Teleplot: every line that starts with ">" is "name:time:value" for the
    // graph. The time (ms since sampling started) is when the sample was
    // TAKEN. Without it, Teleplot uses the time each line ARRIVES at the
    // laptop, and USB delivers lines in bursts, which makes a smooth sine
    // look spiky, with straight lines across the gaps between bursts.
    double timeMs = sample.tick * 1000.0 / ADC_SAMPLE_RATE_HZ;
    Serial.printf(">CH1_mV:%.1f:%.2f\n>CH2_mV:%.1f:%.2f\n", timeMs, ch1, timeMs, ch2);
    if (filterOn) {
      Serial.printf(">CH1_filt_mV:%.1f:%.2f\n>CH2_filt_mV:%.1f:%.2f\n", timeMs, filteredMv[0], timeMs,
                    filteredMv[1]);
    }
  } else {
    // Arduino IDE Serial Plotter: "name:value" pairs separated by commas
    if (filterOn) {
      Serial.printf("CH1_mV:%.2f,CH2_mV:%.2f,CH1_filt_mV:%.2f,CH2_filt_mV:%.2f\n", ch1, ch2, filteredMv[0],
                    filteredMv[1]);
    } else {
      Serial.printf("CH1_mV:%.2f,CH2_mV:%.2f\n", ch1, ch2);
    }
  }
}

// =============================================================================
//                          BAND-PASS FILTER (b)
// =============================================================================

// Runs every sample through the band-pass, then the notch (in every mode, so
// the filters have settled by the time you start plotting). A filter that is
// off passes the signal through unchanged.
void updateFilter(const Sample &sample) {
  for (int ch = 0; ch < CHANNEL_COUNT; ch++) {
    if (!filterOffsetSet) {
      filterOffsetMv[ch] = sample.mV[ch];  // the first reading becomes the "zero"
    }
    float bandPassed = bandpass[ch].process(sample.mV[ch] - filterOffsetMv[ch]);
    filteredMv[ch] = notch[ch].process(bandPassed);
  }
  filterOffsetSet = true;
}

// Sets both channels' filters. order 0 = band-pass off, notchHz 0 = notch off.
// Returns false if the numbers don't make sense (then nothing changes).
bool setFilter(float lowHz, float highHz, int order, float notchHz) {
  BandpassFilter testBandpass;
  NotchFilter testNotch;
  if (!testBandpass.configure(SAMPLE_RATE_HZ, lowHz, highHz, order) ||
      !testNotch.configure(SAMPLE_RATE_HZ, notchHz, NOTCH_Q)) {
    return false;
  }
  for (int ch = 0; ch < CHANNEL_COUNT; ch++) {
    bandpass[ch].configure(SAMPLE_RATE_HZ, lowHz, highHz, order);  // also clears its memory
    notch[ch].configure(SAMPLE_RATE_HZ, notchHz, NOTCH_Q);
  }
  filterOffsetSet = false;  // take a new "zero" from the next reading
  return true;
}

// One line describing the filters, e.g. "band-pass 0.5 - 40.0 Hz, order 4 + 60 Hz notch"
String filterDescription() {
  String text;
  if (bandpass[0].isOn()) {
    text = "band-pass " + String(bandpass[0].lowHz(), 1) + " - " + String(bandpass[0].highHz(), 1) +
           " Hz, order " + String(bandpass[0].order());
  }
  if (notch[0].isOn()) {
    if (text.length() > 0) {
      text += " + ";
    }
    text += String(notch[0].notchHz(), 0) + " Hz notch";
  }
  return text.length() > 0 ? text : String("OFF");
}

// Handles "b <low Hz> <high Hz> <order> [notch Hz]", e.g. "b 0.5 40 4 60".
// 'text' is everything after the b. Numbers may be separated by spaces or commas.
void applyFilterCommand(const char *text) {
  // Read up to 4 numbers
  double numbers[4];
  int found = 0;
  const char *p = text;
  while (found < 4) {
    while (*p == ' ' || *p == ',' || *p == '\t') {
      p++;  // skip spaces and commas
    }
    char *end;
    double value = strtod(p, &end);  // reads one number; 'end' = where it stopped
    if (end == p) {
      break;  // no number here
    }
    numbers[found++] = value;
    p = end;
  }
  if (found < 3) {
    Serial.println("[FILTER] Type  b <low Hz> <high Hz> <order> [notch Hz]  and press Enter, e.g.  b 0.5 40 4 60");
    Serial.println("[FILTER] (order 0 = band-pass off; leave out the notch, or 0, for no notch)");
    return;
  }

  float lowHz = numbers[0];
  float highHz = numbers[1];
  int order = (int)lround(numbers[2]);
  float notchHz = (found == 4 && numbers[3] > 0) ? numbers[3] : 0.0f;
  float maxHighHz = 0.45f * SAMPLE_RATE_HZ;  // must stay below half the sample rate

  if (order <= 0) {
    order = 0;  // band-pass off: the cutoffs don't matter
  } else {
    order = constrain(order, 1, BandpassFilter::MAX_ORDER);
    lowHz = max(lowHz, FILTER_MIN_LOW_HZ);
    highHz = min(highHz, maxHighHz);
  }
  if (notchHz >= SAMPLE_RATE_HZ / 2.0f) {
    Serial.printf("[FILTER] Not changed: the notch must be below %.0f Hz.\n", SAMPLE_RATE_HZ / 2.0f);
    return;
  }
  if (!setFilter(lowHz, highHz, order, notchHz)) {
    Serial.printf("[FILTER] Not changed: the low cutoff must be below the high cutoff (%.1f - %.1f Hz), "
                  "and both between %.1f and %.1f Hz.\n", lowHz, highHz, FILTER_MIN_LOW_HZ, maxHighHz);
    return;
  }
  if (order == 0 && notchHz == 0.0f) {
    Serial.println("[FILTER] OFF. Plot mode sends only the unfiltered signal.");
  } else {
    Serial.printf("[FILTER] ON: %s (plot mode only).\n", filterDescription().c_str());
  }
}

// =============================================================================
//                         FREQUENCY MODE (f): THE FFT
// =============================================================================
// An FFT (Fast Fourier Transform) takes 2 s of signal and works out how much of
// each frequency is in it, in steps of 250 / 512 = 0.49 Hz. Adding up all the
// frequencies inside a band (for example 8 - 12 Hz) gives the band's POWER.
//
// Power is in uV^2 ("microvolts squared") at the electrodes. A sine wave that
// goes up and down by A uV has a power of A x A / 2 uV^2. The square root of
// a power is the RMS size of that part of the signal, in uV.

// The results for one channel
struct Spectrum {
  float bandPower[BAND_COUNT];  // power in each band, uV^2 at the electrodes
  float totalPower;             // the 5 bands added together (0.5 - 40 Hz), uV^2
  float peakHz;                 // the strongest frequency between PEAK_MIN_HZ and PEAK_MAX_HZ
  float linePower;              // power around 60 Hz (mains noise), uV^2
  float dcMv;                   // average voltage at the ADC pin over the 2 s
  float minMv, maxMv;           // lowest and highest reading in the 2 s
  float acRmsMv;                // RMS size of the signal after removing the average, mV at the ADC
};

// Adds one sample to the 2 s ring buffer
void addToHistory(const Sample &sample) {
  for (int ch = 0; ch < CHANNEL_COUNT; ch++) {
    history[ch][historyNext] = sample.mV[ch];
  }
  historyNext = (historyNext + 1) % WINDOW_SAMPLES;  // wrap back to 0 at the end
  if (historyCount < WINDOW_SAMPLES) {
    historyCount++;
  }
}

// Runs the FFT on the last 2 s of one channel and fills in 'result'.
void analyzeChannel(int ch, Spectrum &result) {
  // ---- Step 1: copy the 2 s into the FFT input, oldest sample first ----
  // The ring buffer is full, so the oldest sample is the one at historyNext.
  double sum = 0;
  result.minMv = 1e9;
  result.maxMv = -1e9;
  for (int i = 0; i < WINDOW_SAMPLES; i++) {
    float mV = history[ch][(historyNext + i) % WINDOW_SAMPLES];
    fftReal[i] = mV;
    sum += mV;
    result.minMv = min(result.minMv, mV);
    result.maxMv = max(result.maxMv, mV);
  }
  result.dcMv = sum / WINDOW_SAMPLES;

  // ---- Step 2: get the samples ready for the FFT ----
  //  a) Subtract the average (DC level). Otherwise the big 1670 mV level
  //     would leak into the lowest frequencies and swamp the delta band.
  //  b) Convert mV at the ADC into uV at the electrodes.
  //  c) Multiply by a "Hann window": a smooth bump that fades the start and end
  //     of the 2 s to zero. Without it, the sudden cut at each end smears
  //     power across all frequencies ("spectral leakage").
  //  d) Fill the leftover points (500 .. 511) with zeros: zero padding.
  double acSquaresSum = 0;      // for the RMS of the signal
  double windowSquaresSum = 0;  // how much the window shrank the signal (to correct the power later)
  for (int i = 0; i < FFT_SIZE; i++) {
    if (i < WINDOW_SAMPLES) {
      float acMv = fftReal[i] - result.dcMv;                                     // a)
      acSquaresSum += acMv * acMv;
      float window = 0.5f * (1.0f - cosf((float)TWO_PI * i / (WINDOW_SAMPLES - 1)));  // c) 0 at both ends, 1 in the middle
      windowSquaresSum += window * window;
      fftReal[i] = adcMvToInputUv(acMv) * window;                                // b) + c)
    } else {
      fftReal[i] = 0.0f;                                                         // d)
    }
    fftImag[i] = 0.0f;  // our signal is a plain (real) number, so the imaginary part starts at 0
  }
  result.acRmsMv = sqrt(acSquaresSum / WINDOW_SAMPLES);

  // ---- Step 3: the FFT itself (arduinoFFT library) ----
  fft.compute(FFTDirection::Forward);
  // Turn each frequency's real + imaginary parts into one size ("magnitude").
  // Afterwards fftReal[k] = the magnitude at frequency k x 0.49 Hz,
  // for k = 0 .. FFT_SIZE / 2 (= 0 .. 125 Hz).
  fft.complexToMagnitude();

  // ---- Step 4: add up the power in each band ----
  // This number turns magnitude^2 into uV^2 for one FFT point. The "2" counts
  // the matching negative frequency that the FFT also produces, and
  // windowSquaresSum undoes the shrinking caused by the Hann window.
  const float magnitudeSquaredToPower = 2.0f / (FFT_SIZE * windowSquaresSum);

  for (int b = 0; b < BAND_COUNT; b++) {
    result.bandPower[b] = 0.0f;
  }
  result.linePower = 0.0f;
  int peakIndex = -1;
  float peakMagnitude = 0.0f;

  for (int k = 1; k < FFT_SIZE / 2; k++) {  // skip k = 0 (DC, already removed)
    float freqHz = k * FFT_BIN_HZ;
    float power = fftReal[k] * fftReal[k] * magnitudeSquaredToPower;

    for (int b = 0; b < BAND_COUNT; b++) {
      if (freqHz >= BANDS[b].lowHz && freqHz < BANDS[b].highHz) {
        result.bandPower[b] += power;
      }
    }
    if (fabsf(freqHz - LINE_FREQ_HZ) <= LINE_HALF_WIDTH_HZ) {
      result.linePower += power;
    }
    if (freqHz >= PEAK_MIN_HZ && freqHz <= PEAK_MAX_HZ && fftReal[k] > peakMagnitude) {
      peakMagnitude = fftReal[k];
      peakIndex = k;
    }
  }

  result.totalPower = 0.0f;
  for (int b = 0; b < BAND_COUNT; b++) {
    result.totalPower += result.bandPower[b];
  }

  // ---- Step 5: the peak frequency ----
  // The FFT points are 0.49 Hz apart, so a 10 Hz peak falls between two
  // points. Fitting a parabola through the biggest point and its two
  // neighbors finds where the top really is, to about 0.1 Hz.
  result.peakHz = 0.0f;
  if (peakIndex > 0) {
    float left = fftReal[peakIndex - 1];
    float middle = fftReal[peakIndex];
    float right = fftReal[peakIndex + 1];
    float denominator = left - 2.0f * middle + right;
    float shift = (denominator != 0.0f) ? 0.5f * (left - right) / denominator : 0.0f;  // between -0.5 and +0.5
    result.peakHz = (peakIndex + shift) * FFT_BIN_HZ;
  }
}

// One line per channel that says whether the signal looks usable.
void printSignalCheck(int ch, const Spectrum &s) {
  float linePercent = (s.totalPower > 0.0f) ? 100.0f * s.linePower / s.totalPower : 0.0f;
  Serial.printf(" %s check: DC %.0f mV (min %.0f, max %.0f), AC %.1f mV RMS, %d Hz = %.0f%% of band total -> ",
                CHANNEL_NAMES[ch], s.dcMv, s.minMv, s.maxMv, s.acRmsMv, LINE_FREQ_HZ, linePercent);

  if (s.maxMv >= ADC_HIGH_RAIL_MV) {
    Serial.println("!! SATURATED HIGH (touching the top of the ADC range)");
  } else if (s.minMv <= ADC_LOW_RAIL_MV) {
    Serial.println("!! AT 0 V (amp not connected/powered, or saturated low)");
  } else if (s.acRmsMv < FLAT_RMS_MV) {
    Serial.println("!! FLAT LINE (almost no signal)");
  } else if (s.linePower > s.totalPower) {
    Serial.printf("!! STRONG %d Hz NOISE\n", LINE_FREQ_HZ);
  } else {
    Serial.println("OK");
  }
}

// Analyzes both channels and prints the table. Example:
//   [FREQ] 12.5 s | last 2.0 s of data | FAKE 10 Hz sine + noise
//                 delta    theta    alpha     beta    gamma  |  beta/alpha      peak
//    CH1 uV^2      0.37     0.41   257.02     1.36     1.10  |        0.01   10.0 Hz
//    CH1 rel         0%       0%      99%       1%       0%  |
void printFrequencyReport() {
  Spectrum spectra[CHANNEL_COUNT];
  for (int ch = 0; ch < CHANNEL_COUNT; ch++) {
    analyzeChannel(ch, spectra[ch]);
  }

  Serial.println();
  Serial.printf("[FREQ] %.1f s | last %.1f s of data | %s\n", millis() / 1000.0f, FFT_WINDOW_MS / 1000.0f,
                sourceDescription().c_str());

  // Header row with the band names
  Serial.printf("%10s", "");
  for (int b = 0; b < BAND_COUNT; b++) {
    Serial.printf(" %8s", BANDS[b].name);
  }
  Serial.printf("  | %11s  %8s\n", "beta/alpha", "peak");

  for (int ch = 0; ch < CHANNEL_COUNT; ch++) {
    const Spectrum &s = spectra[ch];

    // Absolute power, uV^2
    Serial.printf(" %s uV^2 ", CHANNEL_NAMES[ch]);
    for (int b = 0; b < BAND_COUNT; b++) {
      Serial.printf(" %8.2f", s.bandPower[b]);
    }
    if (s.bandPower[ALPHA_BAND] > 0.0f) {
      Serial.printf("  | %11.2f", s.bandPower[BETA_BAND] / s.bandPower[ALPHA_BAND]);
    } else {
      Serial.printf("  | %11s", "--");
    }
    Serial.printf("  %5.1f Hz\n", s.peakHz);

    // Relative power: each band / the 5 bands added together
    Serial.printf(" %s rel  ", CHANNEL_NAMES[ch]);
    for (int b = 0; b < BAND_COUNT; b++) {
      float percent = (s.totalPower > 0.0f) ? 100.0f * s.bandPower[b] / s.totalPower : 0.0f;
      Serial.printf(" %7.0f%%", percent);
    }
    Serial.println("  |");
  }

  for (int ch = 0; ch < CHANNEL_COUNT; ch++) {
    printSignalCheck(ch, spectra[ch]);
  }
}

// Called for every sample while in frequency mode
void frequencyModeSample() {
  samplesSinceLastFft++;
  if (samplesSinceLastFft < HOP_SAMPLES) {
    return;  // not time yet
  }
  samplesSinceLastFft = 0;

  if (historyCount < WINDOW_SAMPLES) {
    Serial.printf("[FREQ] Collecting data: %.1f of %.1f s...\n", (float)historyCount / SAMPLE_RATE_HZ,
                  FFT_WINDOW_MS / 1000.0f);
    return;
  }
  printFrequencyReport();
}

// =============================================================================
//                             NOISE TEST (n)
// =============================================================================
// Hold the input at a fixed voltage, record 10 s, and measure how much the
// readings still wobble. That wobble is the noise.
//   RMS noise    = the typical size of the wobble (the standard deviation)
//   peak-to-peak = highest reading minus lowest reading
// Instead of storing all 2500 samples, we keep running totals per channel.

void resetNoiseTotals() {
  for (int ch = 0; ch < CHANNEL_COUNT; ch++) {
    noiseTotals[ch].sum = 0;
    noiseTotals[ch].sumSquares = 0;
    noiseTotals[ch].minMv = 1e9;
    noiseTotals[ch].maxMv = -1e9;
  }
  noiseSamplesCollected = 0;
}

void printNoiseResults() {
  Serial.println();
  Serial.println("========================== NOISE TEST RESULT ==========================");
  Serial.printf(" %d s, %d samples per channel, source: %s, %d ADC read(s) per sample\n", NOISE_TEST_SECONDS,
                noiseSamplesCollected, sourceDescription().c_str(), ADC_READS_PER_SAMPLE);
  Serial.println("          ------------- at the ADC pin ------------ ---- at the electrodes ----");
  Serial.println("                average     RMS noise  peak-to-peak     RMS noise  peak-to-peak");

  for (int ch = 0; ch < CHANNEL_COUNT; ch++) {
    const NoiseTotals &t = noiseTotals[ch];
    double average = t.sum / noiseSamplesCollected;
    // RMS noise^2 = (average of the squares) - (average)^2. The totals are
    // "double" (about 16 digits), so this subtraction stays accurate.
    double variance = t.sumSquares / noiseSamplesCollected - average * average;
    if (variance < 0) {
      variance = 0;  // can only happen by a tiny rounding error
    }
    float rmsMv = sqrt(variance);
    float peakToPeakMv = t.maxMv - t.minMv;

    Serial.printf(" %s (%s) %10.1f mV %10.2f mV %10.1f mV %10.2f uV %10.2f uV\n", CHANNEL_NAMES[ch],
                  CHANNEL_PIN_NAMES[ch], average, rmsMv, peakToPeakMv, adcMvToInputUv(rmsMv),
                  adcMvToInputUv(peakToPeakMv));
  }

  Serial.printf(" \"At the electrodes\" = at the ADC / total gain %.1f (amp %.0f x divider %.3f).\n", TOTAL_GAIN,
                AMP_GAIN, DIVIDER_RATIO);
  if (useFakeSignal) {
    // For the fake signal we know the answer: RMS = sqrt(sine RMS^2 + noise RMS^2),
    // and a sine's RMS is its amplitude / sqrt(2).
    float expected1 = sqrtf(FAKE_CH1_AMPLITUDE_MV * FAKE_CH1_AMPLITUDE_MV / 2 + FAKE_NOISE_RMS_MV * FAKE_NOISE_RMS_MV);
    float expected2 = sqrtf(FAKE_CH2_AMPLITUDE_MV * FAKE_CH2_AMPLITUDE_MV / 2 + FAKE_NOISE_RMS_MV * FAKE_NOISE_RMS_MV);
    Serial.printf(" Fake signal check: the RMS should be about %.1f mV (CH1) and %.1f mV (CH2).\n", expected1,
                  expected2);
  }
  Serial.println("=======================================================================");
  Serial.println(" Output stopped. Type n to run the test again, or p / f (h = help).");
  Serial.println();
}

// Called for every sample while the noise test runs
void noiseTestSample(const Sample &sample) {
  for (int ch = 0; ch < CHANNEL_COUNT; ch++) {
    NoiseTotals &t = noiseTotals[ch];
    float mV = sample.mV[ch];
    t.sum += mV;
    t.sumSquares += (double)mV * mV;
    t.minMv = min(t.minMv, mV);
    t.maxMv = max(t.maxMv, mV);
  }
  noiseSamplesCollected++;

  // Progress, once per second
  if (noiseSamplesCollected % SAMPLE_RATE_HZ == 0 && noiseSamplesCollected < NOISE_TEST_SAMPLES) {
    Serial.printf("[NOISE] %d of %d s...\n", noiseSamplesCollected / SAMPLE_RATE_HZ, NOISE_TEST_SECONDS);
  }

  if (noiseSamplesCollected >= NOISE_TEST_SAMPLES) {
    printNoiseResults();
    outputMode = MODE_QUIET;  // stop, so the result stays on the screen
  }
}

// =============================================================================
//                       HANDLING EACH SAMPLE (in loop)
// =============================================================================

// Forgets the stored signal: used when the source switches between real and
// fake, because mixing the two would give meaningless results.
void clearStoredSignal() {
  historyNext = 0;
  historyCount = 0;
  samplesSinceLastFft = 0;
  dcAverageStarted = false;
  for (int ch = 0; ch < CHANNEL_COUNT; ch++) {
    bandpass[ch].reset();
    notch[ch].reset();
  }
  filterOffsetSet = false;
  if (outputMode == MODE_NOISE_TEST) {
    Serial.println("[NOISE] The signal source changed - starting the recording again.");
    resetNoiseTotals();
  }
}

void processSample(const Sample &sample) {
  if (anySampleYet && sample.fake != lastSampleWasFake) {
    clearStoredSignal();
  }
  anySampleYet = true;
  lastSampleWasFake = sample.fake;

  // These run in every mode, so switching modes gives results right away
  updateDcAverage(sample);
  updateFilter(sample);
  addToHistory(sample);

  switch (outputMode) {
    case MODE_PLOT:       printPlotLine(sample);      break;
    case MODE_FREQUENCY:  frequencyModeSample();      break;
    case MODE_NOISE_TEST: noiseTestSample(sample);    break;
    case MODE_QUIET:      /* nothing to print */      break;
  }
}

// Once per second: warn if samples were lost or late.
void reportSamplingProblems() {
  static unsigned long lastCheckMs = 0;
  static uint32_t lastDropped = 0;
  static uint32_t lastLate = 0;
  if (millis() - lastCheckMs < 1000) {
    return;
  }
  lastCheckMs = millis();

  uint32_t dropped = droppedSamples;  // copy once (the sampling task may change them)
  uint32_t late = lateSamples;
  if (dropped != lastDropped) {
    Serial.printf("[WARNING] %lu sample(s) were thrown away: the output could not keep up. "
                  "Is the Serial Monitor (or Teleplot) open and connected?\n",
                  (unsigned long)(dropped - lastDropped));
    lastDropped = dropped;
  }
  if (late != lastLate) {
    Serial.printf("[WARNING] %lu ADC reading(s) were late: the sampling task missed timer ticks. "
                  "Try a lower OVERSAMPLE_FACTOR or ADC_READS_PER_SAMPLE.\n",
                  (unsigned long)(late - lastLate));
    lastLate = late;
  }
}

// Until the first command is typed, print a short reminder now and then, in
// case the Serial Monitor was opened after the menu was printed.
void printQuietReminder() {
  static unsigned long lastReminderMs = 0;
  if (anyCommandTyped || outputMode != MODE_QUIET) {
    return;
  }
  if (millis() - lastReminderMs >= QUIET_REMINDER_MS) {
    lastReminderMs = millis();
    Serial.println("[QUIET] No output right now. Type p (plot), f (frequency), n (noise test), "
                   "g (fake signal) or h (help).");
  }
}

// =============================================================================
//                              SERIAL COMMANDS
// =============================================================================

void startPlotMode() {
  outputMode = MODE_PLOT;
  Serial.println("\n[PLOT] Streaming both channels: mV at the ADC, DC average removed, 250 values/s each.");
  if (PLOT_FOR_TELEPLOT) {
    Serial.println("[PLOT] To see the graph: close this Serial Monitor, then open Teleplot (see README).");
  }
  Serial.println("[PLOT] Type x to stop.");
}

void startFrequencyMode() {
  outputMode = MODE_FREQUENCY;
  samplesSinceLastFft = 0;
  Serial.printf("\n[FREQ] Every %.1f s: an FFT of the last %.1f s of each channel.\n", FFT_EVERY_MS / 1000.0f,
                FFT_WINDOW_MS / 1000.0f);
  Serial.println("[FREQ] uV^2 = band power at the electrodes. rel = band / all 5 bands. Type x to stop.");
}

void startNoiseTest() {
  outputMode = MODE_NOISE_TEST;
  resetNoiseTotals();
  Serial.printf("\n[NOISE] Recording %d s. Hold the input at a fixed voltage (for example, the amp's\n",
                NOISE_TEST_SECONDS);
  Serial.println("[NOISE] inputs shorted together) and don't touch the wires. Type x to cancel.");
}

void stopOutput() {
  outputMode = MODE_QUIET;
  Serial.println("\n[STOP] Output stopped. Type p, f or n to start again (h = help).");
}

void toggleFakeSignal() {
  useFakeSignal = !useFakeSignal;
  if (useFakeSignal) {
    Serial.printf("\n[FAKE] Fake signal ON: %.0f Hz sine + noise (CH1 %.0f mV, CH2 %.0f mV amplitude).\n",
                  (float)fakeFrequencyHz, FAKE_CH1_AMPLITUDE_MV, FAKE_CH2_AMPLITUDE_MV);
    Serial.println("[FAKE] The pins are NOT being read. Type g again to go back to the real signal.");
  } else {
    Serial.println("\n[FAKE] Fake signal OFF: reading the real pins A0 + A1 again.");
  }
  Serial.println("[FAKE] The stored signal starts over, so frequency results resume in 2 s.");
}

void switchFakeFrequency() {
  fakeAtSecondFrequency = !fakeAtSecondFrequency;
  fakeFrequencyHz = fakeAtSecondFrequency ? FAKE_FREQ_2_HZ : FAKE_FREQ_1_HZ;
  Serial.printf("\n[FAKE] Fake sine is now %.0f Hz.", (float)fakeFrequencyHz);
  if (!useFakeSignal) {
    Serial.print(" (The fake signal is OFF - type g to turn it on.)");
  }
  Serial.println();
}

// Called when a 'b' command is complete (Enter, or a pause in typing)
void finishFilterCommand() {
  filterCommandText[filterCommandLength] = '\0';
  readingFilterCommand = false;
  applyFilterCommand(filterCommandText);
}

// Reads the letters typed in the Serial Monitor (or Teleplot's send box, or
// sent by the slider page)
void handleSerialCommands() {
  while (Serial.available() > 0) {
    char c = Serial.read();

    // In the middle of a "b <low> <high> <order>" command: collect the numbers
    if (readingFilterCommand) {
      if (c == '\n' || c == '\r') {
        finishFilterCommand();
      } else if (filterCommandLength < (int)sizeof(filterCommandText) - 1) {
        filterCommandText[filterCommandLength++] = c;
        lastFilterCharMs = millis();
      }
      continue;
    }

    c = tolower(c);  // 'P' works the same as 'p'
    if (c != '\0' && strchr("pfnxgsh?b", c) != NULL) {
      anyCommandTyped = true;  // they know the commands now, so no more reminders
    }
    if (c == 'b') {
      readingFilterCommand = true;  // the numbers follow
      filterCommandLength = 0;
      lastFilterCharMs = millis();
      continue;
    }
    switch (c) {
      case 'p': startPlotMode();       break;
      case 'f': startFrequencyMode();  break;
      case 'n': startNoiseTest();      break;
      case 'x': stopOutput();          break;
      case 'g': toggleFakeSignal();    break;
      case 's': switchFakeFrequency(); break;
      case 'h':
      case '?': printHelp();           break;
      default:  break;  // anything else (like the Enter key) is ignored
    }
  }

  // A 'b' command with no Enter at the end (some programs send none): use it
  // once nothing more has arrived for 1.5 s
  if (readingFilterCommand && millis() - lastFilterCharMs > 1500) {
    finishFilterCommand();
  }
}

// =============================================================================
//                               SETUP + LOOP
// =============================================================================
void setup() {
  // Room for 4 KB of output waiting to go to the laptop (the default is 256
  // bytes), so a burst of plot lines never has to wait. Must come before begin().
  Serial.setTxBufferSize(4096);
  Serial.begin(115200);

  // Sleep switch: if it is ON at power-up (or when waking up), go straight
  // back to sleep, so a board that is only being charged never runs.
  if (USE_SLEEP_SWITCH) {
    pinMode(SLEEP_SWITCH_PIN, INPUT_PULLUP);  // open switch = HIGH
    delay(SLEEP_SWITCH_DEBOUNCE_MS);
    if (sleepSwitchIsOn()) {
      goToDeepSleep();
    }
  }

  // Wait (up to 5 s) for the USB Serial connection, then a bit longer for the
  // Serial Monitor to attach, so the start-up messages are not lost.
  unsigned long startMs = millis();
  while (!Serial && millis() - startMs < 5000) {
    delay(10);
  }
  delay(1500);

  Serial.println();
  Serial.println("==============================================");
  Serial.println(" STAGE 6: EEG AMPLIFIER TEST BENCH (starting)");
  Serial.println("==============================================");
  Serial.println("[WIFI] WiFi is never turned on in this stage, so the radio adds no noise.");
  Serial.println("[SD] The SD card is not used in this stage. It works the same with or without a card.");

  setupAdc();
  if (!setFilter(FILTER_START_LOW_HZ, FILTER_START_HIGH_HZ, FILTER_START_ORDER, FILTER_START_NOTCH_HZ)) {
    Serial.println("[FILTER] The FILTER_START_... settings don't make sense - starting with the filter OFF.");
  }
  startSampling();
  printHelp();

  // Start in the mode chosen at the top of this file (normally quiet)
  switch (STARTUP_MODE) {
    case MODE_PLOT:       startPlotMode();      break;
    case MODE_FREQUENCY:  startFrequencyMode(); break;
    case MODE_NOISE_TEST: startNoiseTest();     break;
    case MODE_QUIET:      outputMode = MODE_QUIET; break;
  }
}

void loop() {
  handleSerialCommands();

  // Wait up to 10 ms for the next sample, then handle every sample that is
  // waiting in the queue. This waiting does NOT set the sample timing - the
  // hardware timer does that. Samples just wait safely in the queue until
  // loop() gets to them.
  Sample sample;
  if (xQueueReceive(sampleQueue, &sample, pdMS_TO_TICKS(10)) == pdTRUE) {
    processSample(sample);
    while (xQueueReceive(sampleQueue, &sample, 0) == pdTRUE) {
      processSample(sample);
    }
  }

  reportSamplingProblems();
  printQuietReminder();
  checkSleepSwitch();
}
