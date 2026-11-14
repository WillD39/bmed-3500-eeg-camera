"""
analysis - trains and tests the EEG stress classifier, and exports it for the ESP32.

Run from the python/ folder:
    python -m analysis.make_synthetic_data       make fake sessions in data_synthetic/
    python -m analysis.run --data data_synthetic  the whole analysis (see run.py)
    python -m analysis.self_check                 checks the math against scipy and the exported files
    python -m analysis.check_firmware             checks Stage 8's live detector (C++) against this code
"""
