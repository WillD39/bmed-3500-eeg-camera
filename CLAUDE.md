# Rules for changing this project

These rules are for anyone changing NeuroLens, people and AI assistants alike.
The team tests on real hardware and records real participants, so a change
must never break the existing behavior by accident.

## Never

- **Never commit participant data.** `data/` and `data_captures/` hold
  recordings of real people and are git-ignored; keep them that way. The same
  goes for `analysis_results/` (lists participant IDs) and `data_synthetic/`.
  Don't add any of them to git, and don't move recordings into tracked folders.
- **Never commit `include/wifi_secrets.h`** (a real WiFi password).
- **Never turn WiFi on in a recording mode.** RECORDING mode (env:camera,
  env:live_stress) keeps WiFi off, and env:eeg_test / env:stream never start
  it: the radio adds noise to the EEG. A fresh power-up must keep starting in
  RECORDING mode (`POWER_UP_ALWAYS_RECORDS = true`).
- **Never write to the SD card from more than one task.** In RECORDING mode
  only the camera task uses the card (in BROWSER mode, only loop()). Other
  tasks (for example Stage 8's EEG task) send their data to the SD-owning task
  through a queue.
- **Never edit generated files by hand:** `include/stress_model.h`,
  `include/stress_model_testvector.h`, `models/stress_model.json`. Change
  `python/analysis/settings.py` and rerun `python -m analysis.run`.
- Don't push or merge to `main` without the team's OK.

## Always

- **Keep `docs/` in sync with the code.** A change to a program, a command,
  a file format, a folder or a test updates the doc that describes it (see the
  index in `docs/README.md`), including the Wednesday cheat sheet if a step
  changes.
- **When a setting is added, removed, or its value or meaning changes, update
  `docs/07_settings_guide.md`** (name, file, value, what it does, safe range,
  what breaks).
- **One place per setting.** Hardware numbers live in
  `include/hardware_config.h`, app settings in
  `python/stress_task/app_settings.py`, analysis/model settings in
  `python/analysis/settings.py`. Don't copy a value into a second file: include
  or import it (the laptop checks read firmware values from the source files).
- **Keep the board and Python doing the same math.** `src/stage8_live_stress/stress_dsp.h`
  is a line-by-line copy of `python/analysis/signal_processing.py`; change both
  together, then run `python -m analysis.check_firmware` and the board's
  `selftest`.
- **Run the checks before committing:**
  `python python/run_all_checks.py --firmware` must end with
  `ALL 13 CHECKS PASSED`. For a refactor that should not change behavior,
  also compare the compiled firmware with the previous build (RAM/Flash bytes
  equal, same symbols and code).
- **Keep existing code comments**, and add plain-language comments where code
  is unclear. The team are BME students, not embedded or ML specialists.
- **After exporting a new model**, upload env:live_stress and run `selftest`.
- **Safety text stays:** battery-only with electrodes on a person, consent,
  debriefing, IDs not names.

## How the project fits together

- Four PlatformIO environments (`platformio.ini`): `camera` (Stage 5),
  `eeg_test` (Stage 6), `stream` (Stage 7), `live_stress` (Stage 8, the
  default). `src/camera_common/` is shared by `camera` and `live_stress`.
  `archive/` is not built.
- `env:stream` + `python/stress_task/` collect data → `python/analysis/` trains
  and exports `include/stress_model.h` → `env:live_stress` runs it live.
- Python commands: the app and tests from the project folder; the analysis
  from `python/` (`python -m analysis.<module>`).
- Documentation: `docs/README.md`.
