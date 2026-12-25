# Copyright 2026, Mehrab Kooner
# SPDX-License-Identifier: BSL-1.0
"""tools/gesture_prompts.py on Windows: the same prompts, spoken by Windows' own voice (Linux: espeak-ng), with the times
on the clock the driver and the recording tools use on Windows (QueryPerformanceCounter; Linux: CLOCK_MONOTONIC).

Usage: gesture_prompts_windows.py out.csv [rounds]     (GESTURE_PROMPTS_SET as in tools/gesture_prompts.py)
"""
import importlib.util
import os
import subprocess
import sys
import time

here = os.path.dirname(os.path.abspath(__file__))
found = [p for p in (os.path.join(here, "gesture_prompts.py"), os.path.join(here, "..", "tools", "gesture_prompts.py")) if os.path.isfile(p)]
if not found:
    sys.exit("gesture_prompts.py is missing: it belongs in the kit's tools folder")
spec = importlib.util.spec_from_file_location("gesture_prompts", found[0])
prompts = importlib.util.module_from_spec(spec)
spec.loader.exec_module(prompts)

# One PowerShell for all prompts: starting one for each would make the short ones late.
SPEAKER = (
    "Add-Type -AssemblyName System.Speech; $s = New-Object System.Speech.Synthesis.SpeechSynthesizer; "
    "$s.SetOutputToDefaultAudioDevice(); [Console]::Out.WriteLine('ready'); "
    "while ($null -ne ($l = [Console]::In.ReadLine())) { $s.Speak($l); [Console]::Out.WriteLine('said') }"
)


class Voice:
    def __init__(self):
        exe = os.path.join(os.environ.get("SystemRoot", r"C:\Windows"), "System32", "WindowsPowerShell", "v1.0", "powershell.exe")
        self.p, self.left = None, 0
        if os.environ.get("GESTURE_PROMPTS_SILENT") == "1":
            return
        self.p = subprocess.Popen([exe, "-NoProfile", "-Command", SPEAKER], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                  stderr=subprocess.DEVNULL, text=True, creationflags=subprocess.CREATE_NO_WINDOW)
        if self.p.stdout.readline().strip() != "ready":
            self.p = None

    def say(self, text):
        """Starts speaking; returns something to wait() on for the end of the speech (None: no voice, printed)."""
        if self.p is None:
            print(f"PROMPT: {text}", flush=True)
            return None
        self.p.stdin.write(text + "\n")
        self.p.stdin.flush()
        self.left += 1
        return self

    def wait(self):
        while self.left > 0:
            self.p.stdout.readline()
            self.left -= 1


if __name__ == "__main__":
    voice = Voice()
    if voice.p is None:
        print("no Windows voice: the prompts are only printed", file=sys.stderr)
    prompts.now_ns, prompts.say = time.perf_counter_ns, voice.say
    sys.exit(prompts.main())
