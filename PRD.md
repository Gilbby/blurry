# Blurry: PRD

An OBS Studio filter that pixelates one chosen person's face on a webcam, live, while everyone else in the shot stays clear.

| | |
|---|---|
| Status | Draft v1, 2026-12-22 |
| Platform for v1 | Windows 11 x64, OBS 31.1 or later (dev machine runs 32.0.4) |
| Look to match | Large square blocks over the face, as in [docs/example.jpg](docs/example.jpg) |

## 1. Problem and goal

The streamer wants to be on camera without showing their face, and wants guests sitting beside them to appear normally. A blur that covers every face hides the guests. A blur that sits at a fixed position fails as soon as the streamer moves.

**Goal:** lock onto the streamer once, then keep only their face pixelated for the whole stream.

**The rule that decides every trade-off:** showing the streamer's face for even one frame is a failure. Blurring a guest for a moment is only an annoyance. When Blurry is unsure, it blurs.

### Out of scope for v1

- macOS and Linux
- Hiding voice, body, tattoos, name tags, reflections or screens
- Protecting more than one person
- Replacing the face with an avatar or emoji
- Editing recorded video

Remote guests (Discord, browser sources) are separate OBS sources. They stay clear because the filter is added only to the webcam.

## 2. User stories

1. I add Blurry to my webcam and every face is pixelated straight away, before I set anything up.
2. I click **Lock onto me**, pick my face, and guests become clear while I stay pixelated.
3. I move, lean, turn, or swap seats with a guest, and the pixelation stays on me.
4. I leave and come back, and I am pixelated from the first frame I reappear.
5. I drag a slider to make the pixels larger or smaller.
6. I press a hotkey and the whole camera is pixelated instantly.

## 3. Functional requirements

### 3.1 Modes

| Mode | Behaviour |
|---|---|
| **Blur everyone** (default until a face is locked) | Every detected face is pixelated |
| **Blur only me** (default once locked) | The locked face and any unidentified face are pixelated; confirmed guests are clear |
| **Panic** | The whole frame is pixelated until switched off |

### 3.2 Locking onto a person

- **Lock onto me** opens a small dialog with a thumbnail of each face currently visible. The user clicks theirs.
- It then collects 8 to 10 good-quality samples over a few seconds while asking the user to look slightly left, right, up and down. All faces stay pixelated on the output during this.
- The dialog must be hidden from screen capture (`SetWindowDisplayAffinity` with `WDA_EXCLUDEFROMCAPTURE`), because its thumbnails show real faces.
- Never draw thumbnails, boxes, numbers or debug overlays into the filter's output. They would go out live.
- **Remember me** (on by default) saves the face signature so the lock survives an OBS restart. **Forget my face** deletes it.

### 3.3 Identity states

Each tracked face has one state:

| State | Output | Moves to |
|---|---|---|
| **Unknown** (every new face starts here) | Pixelated | *Me* on one strong match; *Guest* after 5 consecutive good-quality checks that clearly do not match |
| **Me** | Pixelated | *Unknown* only, and only after repeated clear non-matches |
| **Guest** | Clear | *Unknown* on any borderline or matching check, on low-confidence tracking, or on overlap with another face |

- Use two match thresholds with an "unsure" band between them. Unsure counts as pixelated.
- Low-quality faces (small, dark, side-on, motion-blurred) can never provide evidence for *Guest*.
- When two faces overlap or cross, both become *Unknown* until identified again. This stops the blur swapping to the wrong person.
- Re-check guests at least once per second.

### 3.4 When the locked face disappears

Face detectors miss heads that are turned away, covered or blurred by motion.

1. Keep pixelating the last known area, following its motion and growing it, for 1.5 seconds.
2. If the face is still missing, pixelate the **whole frame** until the user is found again.
3. Exception: if the face was last seen moving out through the edge of the frame, treat the user as gone and return to normal.

A setting, **If I'm lost**, offers *Pixelate whole frame* (default) or *Keep last area*. The second option carries a warning that it can expose the face.

### 3.5 Pixelation

- Hard-edged square blocks filled with average colour, matching the reference. The outline follows the blocks and has no soft or oval edge.
- **Intensity (1 to 100)** sets how many blocks span the face, so the effect looks the same near or far from the camera:

| Intensity | Blocks across the face |
|---|---|
| 1 | 16 |
| 50 (default) | 10, close to the reference |
| 99 | 4 |
| 100 | One solid colour |

- Below 30, show: "Low intensity may leave you recognisable."
- **Coverage (100% to 250%, default 160%)** sets how far the area extends past the detected face. The default must cover hair, ears, chin and beard, as in the reference.
- Smooth the position and size so the area does not jitter. Smoothing must never let it lag off the face: always cover both the smoothed and the raw box.

### 3.6 Settings panel

Mode · Lock onto me · Forget my face · Remember me · Intensity · Coverage · If I'm lost · Delay · status text.

Status is one of: *No face locked, blurring everyone* / *Locked, you are visible* / *Looking for you, whole frame blurred* / *Error, whole frame blurred*.

Hotkeys: **Panic toggle**, **Blur everyone toggle**. Neither may ever remove protection from the locked face, except that toggling Panic off returns to the previous mode. Panic is one global OBS hotkey that affects every copy of the filter, because OBS does not offer hotkeys on filters.

### 3.7 Webcam resolutions

Blurry must work at every webcam resolution from 320x240 to 3840x2160 (4K), in 4:3 and 16:9, including a change of resolution while running. The user's own webcam is 720p.

- Block size and coverage are relative to the face, so the look is the same at every resolution. Blocks are never smaller than 4 px; at low resolutions use fewer, larger blocks.
- Never upscale the camera for detection. Downscale anything wider than the analysis size.
- At low resolution, faces may be too small to recognise reliably. They then stay *Unknown* and pixelated (section 3.3), so a guest may stay blurred at 320x240. The user is never exposed to make guests clear.
- The delay queue has a memory limit. A 4K frame takes about 32 MB of GPU memory, so at 4K 60 fps the longest allowed delay may be shorter. Show the actual delay used.

## 4. Failure behaviour

| Situation | Required output |
|---|---|
| Model missing, corrupt or fails to load | Whole frame pixelated, error status |
| Detection has not reached a frame when it is due | Repeat the last safe frame; after 500 ms, whole frame pixelated |
| Detection thread crashes or stalls | Same as above |
| Scene switch, source reactivated, resolution change | Clear old buffers; show nothing or full pixelation until a frame is analysed |
| Shader or graphics failure | Output nothing (blank) |

**Implementation trap:** many OBS filters call `obs_source_skip_video_filter()` when something goes wrong. That passes the raw camera through. Blurry must never call it.

### Limits the plugin cannot fix

State these in the README and repeat the first two in the settings panel:

- Turning the filter off (the eye icon), removing it, or starting OBS in Safe Mode shows the raw camera.
- Adding the same webcam again as a new source creates an unfiltered copy.
- If the plugin fails to load, OBS shows the raw camera. Check the preview before going live.
- Pixelation hides a face from viewers but is not guaranteed against someone analysing many frames. Intensity 100 is the safest.
- Re-entering the frame fully side-on may delay detection.

## 5. Technical design

### 5.1 Stack

| Part | Choice | Reason |
|---|---|---|
| Base | [obs-plugintemplate](https://github.com/obsproject/obs-plugintemplate), C++17, Qt 6 | Official template with build and CI |
| Build | Visual Studio 2022 and its bundled CMake | Matches the template; no separate CMake install needed |
| libobs | Keep the template's 31.1.1 pin | Targets 31.1 and later; confirm it loads on 32.0.4 in M0 |
| Detection | YuNet, `face_detection_yunet_2023mar.onnx` | Small and fast; also returns 5 landmarks |
| Recognition | SFace, `face_recognition_sface_2021dec.onnx` | Uses YuNet's landmarks for alignment |
| Inference | OpenCV 4.x, static, CPU (`FaceDetectorYN`, `FaceRecognizerSF`) | One dependency; handles decoding and alignment |

Notes:

- Use the 2023mar YuNet file with OpenCV 4.x. The 2026may file targets the OpenCV 5.x engine.
- YuNet is documented for faces of about 10 to 300 px. Scale the analysis image to 480 px wide (measured: 15 ms per frame, against 26 ms at 640), and look again at a smaller size, so close-up faces stay in that range.
- CPU is the default so the GPU stays free for games and encoding. Add GPU inference only if the performance targets are missed.
- Bundle models with the installer and check their SHA-256 on load. Never download at runtime.

**Licence:** GPL-3.0-or-later. OpenCV 4 and SFace are Apache-2.0, which is not compatible with GPL-2.0-only. YuNet is MIT. Ship all notices.

### 5.2 Pipeline

```
webcam -> render to texture -> delay queue (GPU) --------------> pixelate shader -> output
                 |                                                    ^
                 +-> downscale -> staged readback -> worker thread ---+
                                    detect -> track -> identify    regions per frame
```

1. **Delay queue.** Detection takes time, so an undelayed blur trails a moving face and exposes it. Hold each frame until its own result is ready. Default 100 ms, adjustable from 50 to 300 ms. OBS's `gpu-delay.c` shows the texture queue pattern.
2. **Frame matching.** Tag every frame with an ID. If detection runs on alternate frames, cover skipped frames with the union of the results before and after. Never output a frame with no covering result.
3. **Worker thread.** Holds the models. Never block the OBS graphics thread. Recognition runs only for new, *Unknown* or due-for-recheck faces.
4. **Tracker.** Kalman or constant-velocity prediction with overlap matching.
5. **Once per frame.** OBS may render a filter several times per frame (preview, program, projectors). Capture and advance the queue once per tick, then reuse the result.

**Audio sync:** the delay makes video late. Show the exact number and tell the user to enter it as the microphone's Sync Offset in Advanced Audio Properties.

### 5.3 Code layout

```
src/core/     detector, recognizer, tracker, identity state machine, region planner
              (no OBS or Qt includes, so it can be tested alone)
src/obs/      filter, delay queue, readback, hotkeys, settings
src/ui/       lock-on dialog
data/         pixelate.effect, models/, locale/en-US.ini
tests/        unit tests and the offline clip runner
```

### 5.4 Privacy

- No network access, telemetry or accounts.
- Store only the user's face signature, never images, in the plugin's config folder, encrypted with Windows DPAPI. Do not put it in the scene collection, which people share.
- Guest signatures stay in memory and are discarded when their track ends.
- Never log signatures or frames.

## 6. Acceptance criteria

Reference machine: Intel i5-10300H, GTX 1650, the laptop's 720p webcam. Other resolutions use test video. Performance numbers are targets to measure, not results.

| # | Criterion |
|---|---|
| A1 | **Zero exposed frames** of the locked person across the test clips, checked frame by frame |
| A2 | In good light, a visible front-facing guest becomes clear within 2 s and stays clear for at least 95% of frames, excluding overlaps |
| A3 | After two people cross or swap seats, the blur is on the right person and the guest is clear again within 2 s |
| A4 | With up to 4 faces, at 720p30 on the webcam and at 1080p30 and 4K30 on test video, OBS reports under 1% of frames missed due to rendering lag |
| A5 | The filter adds under 2 ms of render time per frame and under 15% total CPU |
| A6 | Intensity 50 looks like the reference image side by side |
| A7 | Every row in the section 4 table is triggered deliberately and gives the required output |
| A8 | A 2-hour run shows no crash and no steady memory growth |
| A9 | A1 and A7 pass at 320x240, 640x480, 720p, 1080p and 4K, using the test clips rescaled (4K is upscaled, so it checks handling and speed, not real 4K detail) |

### Test clips

The user records these with consenting guests. Keep them out of git.

1. Alone: moving, leaning in, turning fully away, hand over face
2. With one guest: talking, crossing, swapping seats
3. With three guests: entering and leaving
4. Leaving the frame and returning, front-on and side-on
5. Low light, glasses, hat, headphones
6. Fast head movement

Label the locked person's face box in each clip. The offline runner feeds clips through `src/core` and reports exposed frames (any labelled face area not fully covered), guest clear time and swaps. Unit tests cover the identity state machine, region planner and frame matching using synthetic data.

## 7. Milestones

Finish and demonstrate each one before starting the next.

| | Build | Done when |
|---|---|---|
| **M0** | Template renamed to `blurry`, empty filter that blanks the camera | Filter appears in OBS 32.0.4 |
| **M1** | Pixelate shader, intensity, whole-frame mode, Panic hotkey | A6 matches on a fixed area |
| **M2** | Detection, worker thread, delay queue, blur everyone, failure handling | No exposure in clips 1 and 6; A7 passes. **Usable for solo streams** |
| **M3** | Tracking, recognition, lock dialog, identity states, lost-face handling | A1, A2 and A3 pass. **Usable with guests** |
| **M4** | Saved lock, status text, performance work, installer, README | A4, A5 and A8 pass |

## 8. Build instructions

- Read this file fully and start at M0. Commit after each milestone.
- Write tests for `src/core` alongside the code.
- If a requirement conflicts with "when unsure, blur", the blur wins. Record the conflict in `docs/decisions.md`.
- Do not weaken a threshold or test to reach a target. Report the measured number.
- Match thresholds must be tuned on the test clips. Start from the values in OpenCV's SFace demo.
- Ask the user before adding a dependency, changing a default in section 3, or publishing anything.
- Tell the user when a check needs their webcam or a second person. Do not mark it passed without one.

## 9. Later ideas

- **Blurry Camera source:** a source that opens the webcam itself. If the plugin failed to load, the camera would be missing instead of exposed, closing the largest gap in section 4.
- Protect several people
- Gaussian blur, solid block or image cover styles
- GPU inference, macOS and Linux
