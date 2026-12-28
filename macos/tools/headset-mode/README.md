# headset-mode

macOS offers only the PS VR2 modes that the Mac can send. On a MacBook Neo that is 1920x1080, which the headset shows as a flat
screen. This tool gives macOS a copy of the headset's EDID with one VR size added, for both eyes: 4000x2040 at 60 Hz (the headset's own size), the same size at 44.96 Hz (`4000half`: the headset's own 89.91 Hz timing at half the pixel clock) or 39.96 Hz (`4000third`: a third of its 119.88 Hz clock, room for 10-bit colour), or 3200x1632 or 2000x1020 at 89.91 Hz.

    macos/tools/headset-mode/build.sh
    macos/tools/headset-mode/build/headset-mode add 3200            # says what it would do
    macos/tools/headset-mode/build/headset-mode add 3200 --apply
    macos/tools/headset-mode/build/headset-mode undo

- Only a PS VR2 is changed, never the built-in screen or another monitor. Nothing is written to the headset.
- It uses a private Apple call, so a macOS update can break it. It is said to end with a restart (one source, not tried).
- The timings: [vr-modes-on-macos.md](../../../docs/macos-port/audit/vr-modes-on-macos.md). The headset lists 4000x2040 only at 89.91 and 119.88 Hz, and not the smaller sizes.
