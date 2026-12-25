# Blurry

A free OBS Studio filter that pixelates your face on your webcam, live. It can lock onto you, so your guests stay clear.

![A face covered by an oval of pixel blocks](docs/example.jpg)

- Follows your face as you move, and covers every face until you say which one is yours
- Whole pixel blocks in the shape of an oval, with adjustable size and block size
- When it is unsure, it covers more, not less
- Everything runs on your PC. Blurry never uses the network
- Works with cameras from 160x120 to 4K

Like it? [Buy me a coffee](#buy-me-a-coffee).

> **This is an early version.** It passes its tests with stand-in video, but it has been tried on only one real webcam. Always make a test recording before you rely on it. No face blur can promise to work every time.

## What you need

- Windows 10 or 11, 64-bit
- [OBS Studio](https://obsproject.com) 31.1 or later, 64-bit. Tested with 32.0.4
- A webcam

There is no Mac or Linux version.

## Install

1. Download `Blurry-0.1.0.zip` from the [Releases page](https://github.com/Gilbby/blurry/releases). Do not use the green **Code** button: that is the source code, not the plugin.
2. Close OBS.
3. Right-click the zip, choose **Extract All**, and open the extracted folder.
4. Double-click `install.cmd`. Windows may warn you, because the file is not signed. If it does, choose **More info**, then **Run anyway**.
5. Wait for "Blurry is installed", then open OBS.

It is copied to `C:\ProgramData\obs-studio\plugins\blurry`. To remove it, close OBS and run `uninstall.cmd`.

## Set it up

**Do this before you go live. Your real face shows until step 2 is done.**

1. If your webcam is not in OBS yet: under **Sources**, click **+**, choose **Video Capture Device**, and pick your camera.
2. Right-click the webcam source and choose **Filters**. Under **Effect Filters** (the lower list), click **+** and choose **Blurry**. Every face is now pixelated.
3. **With guests:** click **Lock onto me...**, click your own face, and follow the instructions. It takes up to 25 seconds. You stay pixelated, and guests become clear once Blurry is sure they are not you. **Alone:** skip this step.
4. In OBS **Settings > Hotkeys**, set a key for **Blurry: panic**. It pixelates the whole camera at once.
5. Match your sound. The video is held back about 100 ms (200 ms for slow or very small cameras). In the **Audio Mixer**, open your microphone's menu, choose **Advanced Audio Properties**, and enter the delay shown in the filter as **Sync Offset**. It does not have to be exact.
6. Click **Start Recording**, then move quickly, turn your head, cover your face with a hand, and leave and come back. Watch the recording. Your face should never show.

## Settings

| Setting | What it does |
|---|---|
| Mode | Hide only you, every face, or the whole camera |
| Lock onto me / Forget my face | Learns your face, or deletes what was learned |
| If I'm lost | What to do when your face cannot be found. The safest choice pixelates the whole camera |
| Intensity | Higher means bigger blocks. 100 is a solid colour |
| Coverage | Size of the oval. **Keep it at 150% or more.** Parts of your face can show below that |
| Video delay | Time to find your face before each picture is shown |

## Before you go live

- Turning the filter off, removing it, or starting OBS in Safe Mode shows the raw camera.
- Adding the same webcam again as a new source creates an unfiltered copy. In other scenes, use **Add Existing**.
- If the plugin fails to load, OBS shows the raw camera. Check the preview first.
- Only your face is covered. Your voice, tattoos, reflections and name on screen are not.

## If something is wrong

| Problem | Try this |
|---|---|
| Blurry is not in the filter list | Close OBS and run `install.cmd` again. Look under **Effect Filters**, not Audio/Video Filters |
| The whole camera is pixelated | Blurry cannot find your face, or panic is on. Face the camera, add light, or press the panic key again |
| A guest stays pixelated | They may be far away, in poor light, or look like you. Ask them to sit closer and face the camera |
| My webcam is not in the list | Close other programs that use it, and check **Settings > Privacy > Camera** in Windows |
| Sound comes before the picture | Raise **Sync Offset** by 50 ms and record a clap to check |

For anything else, open an [issue](https://github.com/Gilbby/blurry/issues). Attach the log from OBS **Help > Log Files**, but read it first: it can contain names and folders from your PC. Never post a picture of the face you are hiding.

## Your privacy

Your face is kept only as an encrypted list of numbers on your PC, in `%APPDATA%\obs-studio\plugin_config\blurry`. No pictures are saved. **Forget my face** deletes it.

## Very small cameras (160x120)

Guests become clear only when they sit close and look sharp. There is too little detail to be sure about small or soft faces, so those stay pixelated.

## Speed

Measured in OBS 32.0.4 at 30 frames a second on an 8-thread laptop, with four faces in the picture and one locked. The figures are for all of OBS, including playing the test video. The ranges cover several runs; the laptop's own speed varied between them.

| Camera | Processor use | Without the filter | Draw time per frame | Without the filter | Missed frames |
|---|---|---|---|---|---|
| 720p | 13-18% | 1% | 1.3-2.4 ms | 0.6 ms | up to 1 in 900 |
| 1080p | 13-17% | 2% | 1.4-3.2 ms | 0.9 ms | none |
| 4K | 16-22% | 5% | 2.6-5.2 ms | 2.5 ms | up to 1 in 900 |

Before picture buffers were reused, one 4K run missed 22 of 900 frames.

A two-hour run at 720p had no crash. Memory stayed between 608 and 622 MB, and 13 of 216,013 frames were missed.

## Build it yourself

Needs Windows, Git, Visual Studio 2022 with **Desktop development with C++** (its CMake is used), and the Windows SDK 10.0.22621. The first run downloads about 400 MB and builds OpenCV and the OBS libraries into `.deps`, which takes a while.

```powershell
git clone https://github.com/Gilbby/blurry.git
cd blurry
./scripts/build-opencv.ps1
./scripts/build.ps1            # add -Install to copy it straight into OBS
./scripts/package.ps1          # makes the zip in the release folder
```

If PowerShell refuses to run the scripts, first run `Set-ExecutionPolicy -Scope Process Bypass`.

## Test

```powershell
./tests/run-core.ps1    # face tracking, with a portrait moving around a made-up room
./tests/run-people.ps1  # one person hidden and guests clear, in eleven scenes, down to 160x120
./tests/run-ui.ps1      # the lock window; it appears on screen for half a minute
./tests/run-smoke.ps1   # the real plugin inside the installed OBS libraries, 160x120 to 4K
./tests/run-clips.ps1   # your own recordings in the clips folder
```

For the clip check, put a few photos of yourself named `me1.jpg`, `me2.jpg` and so on in `clips` to test hiding only you. It writes a pixelated copy of each recording to `clips/results`. Watch it as well: a clean report is not proof. Git ignores the whole `clips` folder.

The test portraits are official NASA photos of astronauts. They do not mean NASA or the people shown endorse Blurry.

## Buy me a coffee

Blurry is free. If it helps you, you can send a tip in **USDT on the Tron network (TRC20)**:

```
TTWJXMp9kGiG68aopNi38F6ufE1Zo1PyBq
```

Send only USDT on TRC20 to this address. Coins sent on another network may be lost, and crypto payments cannot be undone. Tips are optional and do not unlock anything.

## Licence and credits

Blurry is free software under GPL-3.0-or-later; see [LICENSE](LICENSE). It uses [OpenCV](https://opencv.org) (Apache-2.0), the YuNet face detector (MIT) and the SFace face recogniser (Apache-2.0), whose licences are in `data/models`. Build files come from [obs-plugintemplate](https://github.com/obsproject/obs-plugintemplate). Blurry is not made or endorsed by the OBS Project.

The person in the picture above is astronaut Mae Jemison, in an official NASA photo. NASA and the people shown do not endorse Blurry.
