# Recolor: colour for the camera passthrough (an experiment)

An AI model guesses the colours of the PS VR2's grey camera pictures, on monado-service only. Not part of DriverKit: the driver's
CMake option `XRT_FEATURE_RECOLOR_CAMERA` is off by default, `build-driver.sh` sets it to OFF, and the model isn't in this
repository.

It needs an NVIDIA GPU and ONNX Runtime with CUDA. Everything that isn't code (build, model, recordings, Python environment) goes
into `work/` here, or the folder `RECOLOR_DIR` names:

1. Model: DDColor-Tiny (Apache 2.0). Its source in `work/third_party/DDColor`, `config.json` and `pytorch_model.bin` in
   `work/model`, then `export.py` (PyTorch, onnx, onnxconverter-common).
2. Build: `cmake -S ../monado -B work/build -G Ninja -DXRT_FEATURE_RECOLOR_CAMERA=ON`, then
   `ninja -C work/build psvr2-recolor monado-service tests_psvr2_passthrough_gpu`.
3. Headset: `test-live.sh`. It sets `RECOLOR_ALWAYS=1`: WayVR's room in colour too, otherwise only apps that ask for the room.

Settings (environment): `RECOLOR_COLOUR` 12 (how far apart the colours are), `RECOLOR_VIVID` 1, `RECOLOR_BRIGHT` 0.48
(`test-live.sh`: 0.40), `RECOLOR_LIFT` 1 (below: brighter), `RECOLOR_SHARP` 0.6 (`test-live.sh`: 0.2), `RECOLOR_CLEAN` 8 (pictures the
grain is averaged over), `RECOLOR_HANDS` skin or grey, `RECOLOR_LOOK` 1 (0: the raw guesses), `RECOLOR_NEED` 40 (guesses until a
place's colour is locked), `RECOLOR_HZ` 20.

`test-lit.sh` records the cameras, `colour.sh` colours the recording, `blink.py` measures blinking and grain on it, `bench.cpp` times
a model, `guarded.sh` runs a command at low priority and ends it when VR starts.
