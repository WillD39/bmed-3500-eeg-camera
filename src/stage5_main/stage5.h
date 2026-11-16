// stage5.h
// =============================================================================
// STAGE 5 - shared declarations   (env:camera in platformio.ini)
//
// Every .cpp file in src/stage5_main/ starts with  #include "stage5.h".
// This file holds what more than one of them needs: pin numbers, the two
// modes, the trigger message + sendTrigger(), and the camera settings. Those
// are the same in Stage 8, so they live in src/camera_common/camera_app.h,
// which this file includes.
//
// The files of this program:
//   stage5_main.cpp     setup() + loop(). The start-up banner + boot counter,
//                       picking the mode, the BOOT button, the SD card, and
//                       switching modes.
//   recording_mode.cpp  RECORDING mode = Stage 3 (rolling photo buffer +
//                       triggered events). WiFi is OFF.
// Shared with Stage 8, in src/camera_common/:
//   browser_mode.cpp    BROWSER mode = Stage 4 (WiFi file browser) + the
//                       "Camera settings" web page.
//   camera.cpp          Starting the camera, the camera settings, and the
//                       /camera_settings.json file on the SD card.
//
// The EEG version of this program is Stage 8 (src/stage8_live_stress/,
// env:live_stress): its EEG code calls  sendTrigger(score, TRIGGER_FROM_EEG).
// =============================================================================
#pragma once

// The camera program: pins, modes, triggers, camera settings, BOOT button, SD card
#include "../camera_common/camera_app.h"
