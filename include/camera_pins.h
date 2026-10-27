// camera_pins.h
// -----------------------------------------------------------------------------
// Which ESP32-S3 pins (GPIOs) the camera on the XIAO ESP32S3 Sense is wired to.
//
// These numbers are copied from the official Espressif "CameraWebServer"
// example (the CAMERA_MODEL_XIAO_ESP32S3 block of its camera_pins.h).
//
// How to use it in a sketch:
//     #define CAMERA_MODEL_XIAO_ESP32S3
//     #include "camera_pins.h"
// -----------------------------------------------------------------------------
#pragma once

#if defined(CAMERA_MODEL_XIAO_ESP32S3)

#define PWDN_GPIO_NUM   -1  // no power-down pin on this board (-1 = not used)
#define RESET_GPIO_NUM  -1  // no hardware reset pin (-1 = not used)
#define XCLK_GPIO_NUM   10  // clock signal the ESP32 sends to the camera
#define SIOD_GPIO_NUM   40  // SCCB data  (SCCB is the camera's I2C-like control bus)
#define SIOC_GPIO_NUM   39  // SCCB clock

// 8 parallel data lines that carry the image bytes (Y9 = most significant bit)
#define Y9_GPIO_NUM     48
#define Y8_GPIO_NUM     11
#define Y7_GPIO_NUM     12
#define Y6_GPIO_NUM     14
#define Y5_GPIO_NUM     16
#define Y4_GPIO_NUM     18
#define Y3_GPIO_NUM     17
#define Y2_GPIO_NUM     15

#define VSYNC_GPIO_NUM  38  // pulses at the start of each new frame
#define HREF_GPIO_NUM   47  // high while a row of pixels is being sent
#define PCLK_GPIO_NUM   13  // pixel clock: one tick per data byte

#else
#error "No camera model selected. Put  #define CAMERA_MODEL_XIAO_ESP32S3  before  #include \"camera_pins.h\""
#endif
