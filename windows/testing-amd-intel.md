# Testing the PS VR2 on an AMD or Intel graphics card (Windows)

**This has never run on an AMD or Intel card with a PS VR2.** On an NVIDIA card Monado OpenXR shows its picture in the headset since
2026-12-25. For AMD and Intel the code is written and tested with stand-ins only, because we have no such card that works with
the headset. It may show a picture, or stay dark. Either way your report helps: it says what to do next.

Nothing here changes a setting of your graphics driver or of Windows. Everything is done in the DriverKit app.

**If the headset is on an NVIDIA card**, this page isn't for you: NVIDIA cards work in another way, and have been tried.

## What you need

- **Windows 11.** On Windows 10 the way that AMD and Intel cards need doesn't exist.
- **A graphics card with its maker's newest driver.** Sony names the AMD RX 5500 XT, RX 6500 XT or later for the PS VR2, and no
  Intel card. An Intel card is welcome all the same.
- **The headset's DisplayPort cable in the graphics card itself**, not in the mainboard, and Sony's PC adapter with its power and
  USB. Two graphics cards in the PC: the one that the cable is in is used, you needn't choose.
- **The headset's newest software**, from Sony's PlayStation VR2 App on Steam. With software from before the PC support, Windows
  takes the headset for an ordinary monitor, and then it can't be used.
- **SteamVR closed**, and Sony's app too. Only one program can have the headset.
- An OpenXR program to look at, if you have one. Without one the headset can stay dark even if all is well.

## The test, about 5 minutes

1. Install DriverKit with its setup program, or unpack its zip into a folder of its own, and open it. The note on its Driver tab
   that only NVIDIA cards are supported for now is right, and stops nothing.
2. Leave the settings as they are. Turn the headset on.
3. On the Launcher tab press **Start Monado OpenXR**. Wait 10 seconds and read what the app says.
4. In the same section choose your OpenXR program under "App", press **Launch app**, put the headset on, and look around for a
   minute.
5. Close the program, press **Stop Monado OpenXR** and wait until it says "Stopped". Press it too if the app said that something
   is wrong. The headset's screens should go dark.
6. Below the buttons the app now names a file `report-<date>-<time>.txt`. Press **Open its folder**.

If the headset stayed dark although the app said nothing: once more from step 2, with **Picture through Windows** on
(Settings tab). That makes a second report. Turn the setting off again afterwards.

## What you may see

| What | What it means |
|---|---|
| A picture in the headset | It works, which nobody has seen before on such a card. Please say whether it is upright, steady, and in the right colours |
| The app says that the display wasn't found, or that the graphics driver keeps it from Windows | The driver doesn't show the headset to other programs. We can't change that, but knowing which cards and drivers do is worth a lot |
| The app says that Windows uses it as a monitor of the desktop | Update the headset's software (see above), then try again. If it stays so, send the report |
| The app says that it needs Windows 11 | As it says |
| The headset stays dark and the app says nothing | The report should show how far it came |
| The picture stutters, tears or has wrong colours | The report has the times and the format; say what you saw |

## If something is stuck

- **"Stopped" doesn't come:** wait half a minute. If a button to end it appears in the app, press it.
- **The headset stays dark, also in SteamVR:** press Stop Monado OpenXR, close the app, turn the headset off and on.
- **Still dark, or a monitor is:** restart the PC. On an AMD or Intel card the test writes no setting that would last longer, but
  nobody has tried this on such a card.

If you use SteamVR, start it once after the test. It should get the headset as before; if it doesn't, tell us that first of all.

## What to send

To the person or page that asked you to test:

1. The report file, or both of them.
2. What you saw in the headset, in a sentence or two.
3. The graphics card, and whether the PC has a second one or graphics in its processor.

The report is made on your PC and stays there until you send it. It holds the card and its driver version, the Windows version,
the displays that Windows lists with their maker and model numbers, what was tried and how each step ended. Your Windows user name,
the PC's name, the headset's serial number and Bluetooth addresses are taken out. It's plain text: have a look before you send
it. The files `monado-<date>-<time>.log` and `headset-<date>-<time>.log` beside it are the originals and do hold these, so
please send the report instead.

Uninstalling DriverKit asks whether to keep your settings and logs. The reports go with the logs.
