# The Metal tests (WP-16 to WP-18, WP-23)

Small apps that ask the runtime for Metal, check the answers, draw, and look at the driver's
picture. Everything is off-screen and simulated; no USB device is used.

## Run it

```sh
macos/tests/metal_client/run-tests.sh            # needs build-macos-metal with -DXRT_MACOS_METAL_HANDLES=ON, and hello_xr
macos/tests/metal_client/run-tests.sh /path/to/build-dir
macos/tests/metal_client/run-tests.sh --frames 10000   # more slow frames
macos/tests/metal_client/run-tests.sh --speed          # only the speed of Metal against Vulkan, about 6 minutes
```

About 3 minutes. Exit code: 0 all checks passed, 1 a check failed, 2 it couldn't be built or run.
Logs and pictures (`<name>/app.log`, `picture.png`) are in `build/` beside this file.

## The pictures (WP-17)

| Part | What must happen |
|---|---|
| Known colours (`metal_picture.m`, `compare.c`) | four colours in each eye, different for each eye, in the right eye and the right way up, within 2 of 255: a swapchain for each eye, one array of 2 drawn in a single pass, with depth, quad layers, and all five colour formats |
| The same, wrong on purpose | eyes swapped or upside down has to be noticed |
| 100 sessions | every texture the app was given is gone at the end; one kept on purpose has to be noticed |
| `hello_xr` | the picture with `-g Metal` is the one with `-g Vulkan2`, within 2 of 255; `compare.c` says how pixels on an edge are treated |

The headset is the real PS VR2 driver with the fake USB headset (`macos/tests/fake_headset`).
The known colours are drawn without the lens correction (`XRT_MACOS_FLAT=1`), `hello_xr` with it.

All of these run twice: the driver waits for the app's GPU work (`XRT_MACOS_METAL_CPU_WAIT=0`), and the app does (normal).

## The hand-over (WP-18)

| Part | What must happen |
|---|---|
| `sync_test.m`, the semaphore alone | timeouts, order, a late commit, everybody letting go too early, queues that fail (made up) |
| `metal_picture late` | drawing that is committed only after `xrEndFrame` doesn't hold the app up; session and instance end while the driver waits |
| `metal_picture slow` | heavy work in a wrong colour, the right one last. When the driver is told that a frame is finished, the app's own GPU signal must have come, and every pixel of both pictures must be right |
| `handover.py` | from the driver's own log: it begins no picture before the GPU is done with the app frame in it |
| The same with the driver's wait taken out | both checks have to notice. The test app does that to the running process; the driver has no such switch |
| `--speed` (`speed_app.m`, `speed_table.py`) | a table, no pass or fail |

`handover.py` also fails if the app drew in a picture that the driver still read.

## Pictures given back too early (KI-22, WP-23)

`speed_app ... reuse` shows a frame twice, leaves it on the display for 60 ms and asks for its pictures; the frame has the left eye's
picture in two layers. `reuse.py` fails if the app got one before the driver's last read of it was over. The app also checks that the
other pictures come at once, that all do after the session's end, and that the one on the display comes after a while when the app never
sends a newer frame. Metal both ways and Vulkan, 20 rounds each.

## The sign-in checks (WP-16)

| # | What the app does | What must happen |
|---|---|---|
| 1 | create an instance with `XR_KHR_metal_enable` enabled; list the extensions | the list contains `XR_KHR_metal_enable` |
| 2 | call `xrGetMetalGraphicsRequirementsKHR` | `XR_SUCCESS`; `metalDevice` is the same device object `MTLCreateSystemDefaultDevice` returns (this Mac's GPU) |
| 3 | `xrCreateSession` with the binding's `commandQueue` NULL, after the requirements call | `XR_ERROR_GRAPHICS_DEVICE_INVALID` |
| 4 | `xrCreateSession` with a queue whose device is another object, after the requirements call | `XR_ERROR_GRAPHICS_DEVICE_INVALID` |
| 5 | `xrCreateSession` with a real queue, **without** the requirements call | `XR_ERROR_GRAPHICS_REQUIREMENTS_CALL_MISSING` |
| 6 | `xrCreateSession` with everything right | `XR_SUCCESS` (WP-16 still had a stub that failed here) |
| 7 | `xrCreateSession` with the binding, but the extension was not enabled at instance creation | `XR_ERROR_FUNCTION_UNSUPPORTED` — the answer this runtime gives for every graphics binding whose extension is not enabled (Vulkan and D3D included) |

Each case gets a fresh instance and system, because "requirements asked for?" and the
cached device live in the system.

## The stand-in for "another GPU"

This Mac has exactly one Metal device, so a real queue on a second GPU cannot be made.
Check 4 uses `MetalClientFakeQueue`, an object whose `-device` answer is a different,
stable, non-Metal object. The runtime's check is a pointer comparison against the device
the requirements call returned, so this proves the check fires for "not the device the
requirements named". A real two-GPU Mac does not exist on Apple Silicon, so there is
nothing further to confirm on hardware for this case.

## How the runtime is loaded

The same way `macos/tests/fake_headset/fake_app.c` does it (`hello_xr` uses its loader): `dlopen` the runtime dylib
and negotiate the loader interface, so no OpenXR manifest and no loader are needed. The
sign-in run uses `XRT_COMPOSITOR_NULL=1`, the headless environment the fake headset's
`fake_app` uses: no window and no picture, while every check above still runs (the checks
live in the OpenXR layer). Every run has the fake USB headset in place of libusb, so a real
one is left alone even when it is plugged in.

## Evidence level

Simulated. The checks run against the runtime built from this tree with
`-DXRT_MACOS_METAL_HANDLES=ON`; nothing here says anything about a headset.
