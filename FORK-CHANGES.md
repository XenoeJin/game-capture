# Fork changes

This is an unofficial personal fork of [Game Capture](https://github.com/steveseguin/game-capture)
(AGPL-3.0), based on the tag `v0.2.71` (`cd5397d`). This file records what the fork changes, why,
how each change was tested, and whether it could be offered to the original project.

The branch `fork/main` is public at https://github.com/XenoeJin/game-capture since 30 Dec 2026.
Nothing has been submitted to the original project.

## How the history is organised

The branch `fork/main` holds one commit per purpose on top of `v0.2.71`, in the order of the table
below. Each commit builds on its own. Commits 1 to 5 touch only the engine and do not depend on the
fork's user interface, so each can be lifted out separately.


| # | Commit title | Kind | Offer upstream? |
|---|---|---|---|
| 1 | Fix crash on repeated go-live with the NVIDIA H.264 MFT | Bug fix | Yes, best candidate |
| 2 | Cameras: support DirectShow-only cameras and list each camera's own modes | Bug fix + feature | Yes, after the gaps below |
| 3 | Audio: apply the per-device input map in stereo and mono as well | Feature | Yes |
| 4 | Window list: leave out the app's own windows | Small fix | Yes |
| 5 | Metrics: track whether the captured picture is still changing | Feature (engine half) | Yes, with a small display change |
| 6 | Fork only: separate settings, data folder and window title | Fork identity | No |
| 7 | One instance per user; a second launch brings the window back | Feature | Possibly, needs renaming |
| 8 | User interface: tabbed layout, audio mixer and routing panel, presets, clearer statistics | Redesign | Not as one piece; see below |

## The changes

### 1. NVIDIA H.264 crash on repeated go-live

- **Problem:** with the encoder on Auto, going live a second time often crashed the app.
  Baseline: 7 crashes in 16 go-live cycles.
- **Cause:** the warm-up encoder was released while NVIDIA's Media Foundation transform still had
  work queued on a work-queue thread, which then wrote into freed memory. The crash dump shows a
  write to address 0x24 from `nvEncMFTH264x.dll+0x1DD66`, called through `mfplat.dll`.
- **Change:** shut-down NVIDIA transforms are kept alive for a short time and released later.
- **Files:** `native-qt/src/video/video_encoder.cpp`
- **Tested:** 41 go-live cycles on the StreamPC and 10 on a laptop, no crash.
- **Upstream:** suitable as it stands. About 30 lines, self-contained.

### 2. DirectShow-only cameras and camera modes

- **Problem:** OBS Virtual Camera and vMix Video did not appear as cameras, because they register
  only with DirectShow and the app looked only at Media Foundation. Camera size and frame rate were
  chosen from a fixed list the camera might not support.
- **Change:** DirectShow-only cameras are listed (id prefix `dshow:`) and captured through a
  DirectShow graph: NV12 converted to BGRA (BT.709, limited range), RGB32 as fallback. The graph
  runs without a reference clock, so every frame is delivered when it arrives; with a clock the
  frames were held back and the picture froze. `CameraCapture::getModes` returns the sizes and
  frame rates a camera offers, for both kinds of camera.
- **Files:** `native-qt/src/video/camera_capture.cpp`, `include/versus/video/camera_capture.h`,
  and `listCameraModes` in `versus_app.cpp/.h`
- **Tested:** OBS Virtual Camera at 1080p60 on two PCs; 8,999 frames in a row each different at the
  viewer; same behaviour as Spout under packet loss.
- **Gaps before offering upstream:** a vMix camera while vMix is running is untested; Linux and
  macOS builds are untested and may need a `getModes` stub.

### 3. Input map in stereo and mono

- **Problem:** choosing which inputs of an audio interface are sent only worked in six-channel mode.
- **Change:** the explicit input map is also applied for stereo and mono.
- **Files:** `native-qt/src/audio/audio_format_converter.cpp/.h`, one block in `versus_app.cpp`
- **Tested:** tones through a virtual cable: swap, one side silent, mono, automatic. A real
  multi-input interface has not been tested.
- **Upstream:** suitable. The original app needs a way to set the map in stereo for it to be
  visible; the fork's routing panel (part of commit 8) does that.

### 4. Own windows left out of the window list

- **Files:** `native-qt/src/video/window_capture.cpp` (4 lines)
- **Upstream:** suitable.

### 5. Picture-still-changing metric

- **Problem:** a frozen source still reports a full frame rate. This hid a real fault during the
  fork's own testing.
- **Change:** a sparse signature of each captured frame gives the count of pictures that differ
  from the one before and the time since the last change (`StreamMetrics::videoPicturesChanged`,
  `secondsSincePictureChange`).
- **Files:** `versus_app.cpp/.h`
- **Display (in commit 8):** Statistics shows "N new" pictures per second and "Picture unchanged
  for N s" after 5 seconds; the bottom bar shows the same warning. `stats_panel.cpp/.h` and two
  blocks in `main_window.cpp`.
- **Tested:** still and moving scenes on two PCs; a viewer comparing frames agreed.
- **Limit:** the app cannot tell a still image from a stuck source, so the wording says so.
- **Upstream:** suitable together with the `stats_panel` part, which is small and separate.

### 6. Fork identity (not for upstream)

Settings in `HKCU\Software\VDO.Ninja\Game Capture Fork`, data in `%LOCALAPPDATA%\GameCaptureFork`,
window title "Game Capture Fork (unofficial build)". This is what lets the fork run beside an
installed Game Capture without sharing settings, logs or crash reports.

### 7. Single instance

- **Change:** a second launch signals the running copy to show its window (also from the tray) and
  exits. Skipped for headless, temporary-settings, settings-directory and local-control runs.
- **Files:** `native-qt/src/main.cpp`
- **Upstream:** the pipe name contains "GameCaptureFork" and would need renaming.

### 8. User interface

One commit, almost all in `native-qt/src/ui/main_window.cpp`. It was written as a redesign and its
parts overlap in that file, so they are not separate commits. To offer any part upstream it would
have to be re-applied by hand on the original layout. The parts:

| Part | What it does | Could stand alone upstream? |
|---|---|---|
| Tabs and bottom bar | Stream, Video, Audio, Network, Statistics tabs; fixed bar with status, summary, meter, Go Live | No, it is the redesign itself |
| Paste a VDO.Ninja link | Fills stream ID, room, password and label from a pasted link | Yes |
| Presets | "Bridge 1080p60 stereo" and "six channels" buttons | No, specific to this set-up |
| Audio mixer rows | Computer sound, Microphone / input and Mix rows with meters; meters run while idle | Partly (idle meters) |
| Live preview | The preview is drawn by the graphics card (Direct3D 11, own window and thread, in step with the display) at the source's full frame rate, for application window, camera and Spout. Before going live the source is opened only for the preview and released when the stream starts; while live the stream's own frames are shown. Stops when the Stream tab or the window is not showing. A "Live preview" tick box turns it off. Files: `src/ui/preview_surface.cpp`, `include/versus/ui/preview_surface.h`, `setPreviewSink` in `versus_app` | Yes, Windows only as written |
| Level meters | -60 to 0 dBFS peak scale with the same colour points as OBS: green, yellow from -20, red from -9. A tick holds the highest recent level for a second; the right-hand end and outline stay red for three seconds (or until clicked) after reaching -1 dBFS. Bar and number both show peak | Yes |
| Mute on the bottom bar | "Mute mic" beside Go Live, in step with the Audio tab's button | Yes |
| Input routing panel | Automatic or Custom; ASIO devices are Custom only, starting from inputs 1 to 6 in order. Each row has a level bar and a dB reading. Custom picks which interface inputs feed each sent channel, with a level per input. Rows can be changed while live and the levels keep running (engine: `setLiveMicrophoneMap`, `takeInputChannelPeaks` in `versus_app`). Automatic/Custom itself is locked while live | Yes, with change 3 |
| Six per-channel meters | Shown while live in six-channel mode, refreshed about 8 times a second | Yes |
| Camera size and rate | Lists the camera's own modes; re-read on focus and Refresh; warning below 640x360 | Yes, with change 2 |
| Close prompt | Closing the window asks: Quit, Keep running in tray, Cancel | Yes |
| Spout re-select | The last Spout sender is selected again when it reappears | Yes |
| Statistics | Problem lines coloured; captured rate for Spout; frozen-picture display | Yes |
| Wording | "Application window", Computer sound choices, old "microphone as computer sound" value turned off | Mostly taste |
| Small fixes | Mouse wheel no longer changes a focused number box after a tab switch; greyed routing rows show the normal order; stereo preset turns RED back on | Yes where the original has the same control |

## Later changes (29 Dec 2026)

- **Automatic input routing sends inputs 1 and 2.** With a microphone/input device of more than two
  inputs, the original averages the odd inputs into left and the even ones into right (six inputs:
  each side at a third of the level, -9.5 dB, and every input is sent). Automatic now sends inputs
  1 and 2 at full level; other inputs need Custom. Six-channel mode and Computer sound are unchanged.
  `versus_app.cpp` (microphone callback), panel text in `main_window.cpp`.
- **Automatic / Custom can be switched while live** (`setLiveMicrophoneMap` takes an optional map).
- Bottom-bar mute reacts to accessibility toggles; "Mic muted" is white on red; the Stream tab's
  audio summary follows the device lists.
- Tested on the StreamPC with six steady tones at different levels on a six-input cable, reading
  the encoder input: Automatic -20.0 / -14.0 dBFS (inputs 1/2), Custom 3/4 -10.5 / -8.0, back to
  Automatic -20.0 / -14.0, all switched live; bar mute through UI Automation silenced the input.
  Found by the G16 laptop session on build 0e28f57. Upstream-suitable as a behaviour fix, but it
  changes what existing users of multi-input devices get, so it needs the author's agreement.

- **Sound bitrate list and defaults.** The Opus bitrate is a list of common values (64 to 510 kbps)
  with "Custom" for anything else. Stereo defaults to 160 kbps, the lowest common bitrate at which
  the received sound could not be told from the original on the real chain. Choosing six channels
  sets 510. The stereo preset, which turns RED on, used 192 until `da3738e` and uses 160 since (Jin's choice): RED halves the packet length to 5 ms,
  and 160 with RED measured lower than 160 without it. Figures in `RESULTS.md` (folder above).
- **Routing changes fade over one block** (about 10 ms) instead of cutting, and Custom rows are
  remembered per device when Automatic is chosen in between.
- **Firewall.** The fork checks for its own rule, "Game Capture Fork WebRTC UDP", never the official
  app's. The start-up notice offers "Add the rule" (Windows asks for administrator rights) or
  "Not now", and `tools/fork-add-firewall-rule.cmd` / `fork-remove-firewall-rule.cmd` do the same
  from beside the program. Not run on the StreamPC: the notice was only answered "Not now".
- Exit prompt buttons are one size; the two volume boxes have spoken names; the bar mute button
  says "Unmute" when muted.

### Installer and firewall rule per copy (`f39c559`)

- `native-qt/fork-installer.nsi` builds a setup program for the fork. It shares no name with
  `installer.nsi`: folder `Program Files\Game Capture Fork`, registry `HKLM\Software\GameCaptureFork`,
  uninstall key `GameCaptureFork`, shortcuts "Game Capture Fork". It closes the fork by full
  path (the official script uses `taskkill /IM game-capture.exe`, which would close both apps),
  refuses the official app's folder, and carries the Visual C++ runtime. Built by
  `C:\game-capture-fork\fork-installer.ps1`; needs NSIS. Silent install and uninstall tested
  (see RESULTS.md); `36e0eaa` fixes closing the running fork from the 32-bit setup.
- Firewall: several rules may share the name "Game Capture Fork WebRTC UDP", one per program
  location. The app accepts any rule naming its own program; the app, the scripts and the
  installer add or delete only the rule for their own program.
- "Add the rule" reports its outcome in a message box (it looks for the rule for up to 12 s).

### Route label and preset buttons (`ba08da7`, `8ed195c`)

- **Route to viewers in plain words** (`ba08da7`). The Statistics route line showed the raw
  candidate type; "STUN" read as if a server carried the stream, which it does not. It now shows
  "Direct (same network)" for HOST, "Direct" for STUN, "Relay server (not direct)" for TURN/RELAY,
  "Checking..." for UNKNOWN and "No viewers" for no peers. The diagnostics keep the technical
  names. `updateOperatorHealthUi` in `main_window.cpp`.
- **Same network decided by the viewer's address** (`330a29f`). A browser hides its host address,
  so a viewer on the same computer or network is learnt as peer-reflexive and read "Direct" (found
  by the G16 laptop on `8ed195c`). `WebRtcClient::selectedRemoteIsLocal` and `isLocalNetworkAddress`
  (loopback, private, link-local; unit test in `test_webrtc_client.cpp`); `ConnectionHealth::candidateLocal`
  is true when no viewer is relayed and every viewer's address is local. Seen live on the StreamPC:
  a browser viewer on the same PC reads "Direct (same network)", adding a viewer from another
  network changes the line to "Direct", and it returns when that viewer leaves.
  The same commit makes the fork's uninstall page say that a running fork is closed.
- **Your own presets as buttons** (`8ed195c`). The original's saved profiles (Profiles menu) also
  appear as buttons beside the two built-in presets, with "Save as preset...". Right-click a
  button deletes it. Both places share one store and one list of settings: video and sound
  settings only, never the source, microphone or destination. The first four have buttons; all
  are in the menu. `main_window.cpp`, `main_window.h`. Upstream-suitable as a small addition.

### Small interface fixes (30 Dec 2026, evening)

All in `native-qt/src/ui/main_window.cpp`; seen in the running app on the StreamPC.

- **Routing dropdown shows up to 24 rows**, so a 20-input interface fits without scrolling. Not seen
  with a real many-input interface here; the same setting is used for the device list.
- **Quit prompt:** the focused button's dark outline made it look smaller than the other two. The
  prompt uses a light outline; all three measure 148 x 34.
- **Remote control token row is always shown**, greyed out until the box is ticked. Showing and
  hiding it (in two places) changed the page's height and made the Network tab jump: ten frames
  around the click were all identical after the change, three different ones before.
- **View link wraps inside its column.** A long link (room, password and options) had no place to
  wrap and widened the Stream tab into a sideways scroll. The shown text has invisible break points
  after each "&" and "/"; the link can be clicked but no longer selected, and "Copy view link" copies
  the real one. Checked live with a 120-character link at 1120 x 860.
- **Minimum window width 1060** (was 900), below which the bottom bar's buttons were cut off.

### Frame rate, viewer counts and collapsed groups (30 Dec 2026, late)

- **Frame rate is the full-quality stream's.** With "Send 640x360 to room guests and directors" on,
  the 30 fps low-quality stream's frames were added to the same counter, so 60 fps read as 90 (the
  original does the same). `versus_app.cpp` now counts low-quality frames apart and uses them only
  while no full-quality frame has gone out for a second. Seen live in a room: one scene viewer and
  one director, 60.0 fps; director only, 30 fps. Upstream-suitable.
- **Viewer counts say what they count.** The bottom bar reads "N watching", with "(M connected)"
  when more connections exist than take video; Statistics reads "Connected" and "Watching
  (receiving video / audio)". The "(M connected)" form was not seen live.
- **Opening a collapsed group no longer shifts the page sideways.** Each tab's scroll bar space is
  always reserved, and the opened group is scrolled into view.
- **Only the preview is a native window** (`src/main.cpp`, `AA_DontCreateNativeWidgetSiblings`). The
  live preview is a native window for Direct3D; Qt's default then made every other widget native
  too: 252 child windows in the fork against 0 in the unchanged 0.2.71, with the preview on or off.
  Windows moves a child window's pixels at once and Qt repaints later, so any layout change showed
  a half-moved page for about 40 ms (seen when a collapsed group opened). Now 1 child window, and
  ten frames grabbed around the click show the final picture from the first one. Preview checked
  idle and live at 60 fps afterwards.
- **Starting window is taller** (was 1120 x 820): 1000 high, or 32 px short of the screen's free
  height if that is less (969 on a 1080p screen). On a fresh start, after "Reset to Defaults", and
  once for a size saved by an earlier build (`window/tallDefaultApplied`); after that the user's
  size wins. At 820 the Stream tab was 5 px too tall and always showed a scroll bar. A window grown
  to exactly the full free height came back maximised at the next start, hence the 32 px. Seen on
  the StreamPC: old size grows once, a hand-set size is kept, nothing to scroll while live.
- **The chosen camera is remembered** (`camera/device`) and selected again at the next start when
  it is listed and the app is idle, as the Spout sender already was. Without it the preview was
  empty and Go live disabled after every restart. Seen with the OBS Virtual Camera.
- **The scroll bar is invisible while there is nothing to scroll.** Its space stays reserved (see
  above), so pages do not shift when it appears.
- Known and left alone: with several viewers the audio bitrate shown is the total over all viewers
  (two viewers at 256 kbps with RED read 1039 kbps).

### Cameras no longer freeze the interface (30 Dec 2026)

A fault of the fork's idle preview, found from the fork's own log after Jin reported a freeze on
clicking "NDI Webcam Video".

- `CameraCapture::startCapture` waits for the camera's first picture, up to 8 seconds. The idle
  preview called it on the interface thread, so a camera that sends nothing (an NDI webcam without a
  source, OBS Virtual Camera while OBS is closed) froze the whole app for 8 seconds, and a stale
  failure time made it try again half a second later, in a loop.
- `IdlePreviewSource` now opens a camera on a thread of its own, in a session object that owns the
  capture. Letting the preview go while it is still opening cancels the wait
  (`CameraCapture::cancelPendingStart`, new, about 100 ms) and the session closes itself on that
  thread. A camera that sent no picture is tried again every 15 seconds.
- Reading a camera's sizes and rates (about 270 ms, `refreshCameraModes`) also runs on a thread of
  its own with its own capture object; `applyCameraModes` fills the lists when they arrive, and the
  preview waits for them so the camera is opened once.
- The message shown in the preview's place for a selected camera ended with the original's
  "Camera opens when streaming starts", which the idle preview made untrue. Its last line now says
  what is happening: "Opening the camera for the preview...", "No picture from this camera. Check
  that its source is running; trying again every 15 seconds", or, with the preview unticked,
  "Live preview is off. The camera opens when streaming starts". Seen in all three states.
- Measured by asking the window to answer a message every 100 ms: after clicking an NDI webcam
  with no source the longest answer was 6 ms over 12 s and 0 ms over 26 s that included a failed
  open and a retry. Before, the log shows 8-second opens back to back. OBS Virtual Camera still
  previews at 60 fps and goes live.

### The fork's own version (30 Dec 2026)

- The fork is numbered `<official version>-fork.<N>`, first `0.2.71-fork.1`. `N` is the one line in
  `native-qt/FORK_RELEASE`; it restarts at 1 when the fork moves to a new official version.
- `native-qt/cmake/fork_version.cmake` runs on every build and writes `fork_version.h`: the plain
  number when HEAD is the commit tagged `v<number>` with nothing changed, otherwise
  `<number>+<commit>` (and `.changed` with uncommitted edits), so an in-between build can always be
  told from a release.
- Shown in Help > About and at the foot of the Statistics tab; the setup program and Windows'
  installed-apps list use the same text. `APP_VERSION` stays the official version: it is what the
  app tells viewers and what the update check compares.
- The update line no longer offers the official installer as an update. It reads "Based on the
  latest official version (0.2.71)" or "Official v0.2.72 is out; this fork is based on 0.2.71",
  with a link named "Official releases".
- **Making a release:** raise `FORK_RELEASE`, commit, tag the commit `v<number>`, build, then
  `fork-installer.ps1` (folder above the repository) names the setup program after the version.

### Statistics: per viewer, total, and a connections list (30 Dec 2026)

- The video and audio bitrates the app measures are everything sent, added up over all viewers
  (`videoBytesSent_`, `audioBytesSent_` in `versus_app.cpp`), not the encoder's output. With several
  viewers the Statistics rows now read "N kbps per viewer | M kbps total to K viewers", followed by
  the value set in the app, and for sound "sent twice by RED" when that applies. With one viewer
  the row is the plain figure and the set value.
- Per viewer for video is the total scaled by the share of a full-quality viewer's connection
  among all connections; the per-connection rates are measured on the wire over their own window,
  so it is an estimate. For sound it is the total divided by the viewers receiving sound.
- A "Connections" table on the Statistics tab lists every connection: viewer label or id, role,
  route (same network, direct, relay), quality (full or the 640x360 room stream), whether it
  receives video and sound, its video rate, delay, loss and resent packets. Filled from
  `buildDiagnosticsJson()` once a second, only while that tab is showing. The diagnostics gain
  `transport.remote_is_local`. The original's View > Viewer statistics window is unchanged.
- Seen live in a room with two scene viewers and a director: 11121 kbps per viewer, 24515 total
  (set: 12000); sound 521 per viewer, 1564 total (set: 256, sent twice by RED); three rows.

### Match Source resolution (31 Dec 2026)

- The Resolution list has "Match Source": the output is the selected window's or Spout sender's
  exact size, so a 3440x1440 game is sent as 3440x1440 instead of 1920x1080 with black bars. Two
  things can change the size: the encoder needs even numbers (an odd side loses one pixel), and a
  source larger than 3840x2160 is scaled down in the same shape. A line under the box says what is
  being sent. (The first version scaled the short side down to 1080; Jin asked for the exact size.)
- It is a mode, saved as `video/matchSource`: the size follows the source when another one is
  selected and is re-read at go-live. Picking another size, typing one, or applying a preset turns
  it off. The box itself always holds a plain size, so everything that reads it is unchanged.
  `setMatchSource`, `applyMatchSource` in `main_window.cpp`.
- While it is on, the box shows the size followed by "(Match Source)", for example
  "3440x1440 (Match Source)". `canonicalResolution` ignores that suffix, so saving, go-live and the
  preview still read the plain size.
- A camera is not affected; it has its own size list.
- Seen on the StreamPC: a 784x471 window gives 784x470, a 1920x1032 window gives 1920x1032, and a
  stream to a throwaway ID was encoded at 784x470. Not tried with a source larger than the 1080p
  screen here (a real ultrawide game) or with a Spout sender of another shape.

### Six-channel meters per source (31 Dec 2026)

- In six-channel mode the Audio tab had one row of six meters, for the mix. While live it now has
  three labelled rows: "Computer sound, six channels" under the Computer sound row,
  "Microphone / input, six channels" under the Microphone / input row, and "Mix, six channels".
  A source's row shows its six channels after its own level and before the mix, and is shown only
  when that source is on.
- Engine: `primaryChannelPeaks_`, `additionalChannelPeaks_`, `getPrimaryChannelPeak`,
  `getAdditionalChannelPeak` in `versus_app`, filled where each source's level is measured. The UI
  maps them to the rows the same way as the single meters (with computer sound off, the input is
  carried as the engine's primary source). `updateChannelMeterRows` in `main_window.cpp`.
- Seen live on the StreamPC with a two-channel input in six-channel mode: the input's row and the
  mix row showed channels 1 and 2 at -12 dB and the rest empty; the computer row was shown, empty.
  Not seen with sound on the computer row, or with a six-channel input: the six-channel virtual
  cable refused the test tones that day (waveOut errors 11 and 4).

### Connections that have left are no longer listed (31 Dec 2026)

- Reported by Jin from a live room: connections that had left stayed in the Connections table, and
  their route changed from "Same network" to "Direct". The engine keeps a dropped connection for
  90 seconds (`kDisconnectedPeerPruneMs`) in case it comes back, and the table listed every session
  the diagnostics hold. A closed connection has no address left to judge, hence "Direct".
- The diagnostics gain `transport.connected` (the transport's state is Connected) and the table
  lists only those. `VersusApp::connectedPeerCount()` gives the same count to the "Connected" line
  and to "(N connected)" on the bottom bar, which used the engine's total. The "full quality / low
  quality" breakdown on that line is gone; the table's Quality column shows it per connection.
- Seen on the StreamPC with two browser viewers: both listed; one closed at 01:33:10 and the list
  and both counts showed one within about a second; with none left, zero rows and "No viewers".

### Room stream size and bitrate; viewer limit counts video receivers (31 Dec 2026)

- **The smaller stream for room guests and directors is adjustable.** It was fixed at 640x360,
  2000 kbps. The Network tab has a Size list (640x360, 854x480, 960x540, 1280x720) and a Bitrate
  box (300 to 8000 kbps) under "Send a smaller picture to room guests and directors"; the defaults
  are the old values. `StartOptions::roomLqWidth/Height/BitrateKbps`, held in `roomLqWidth_` and
  friends, replace the `kLq...` constants everywhere they were used, including the struggling-viewer
  fallback that shares this encoder. Still H.264 only and 30 fps: the stream is encoded in software
  as H.264 and a connection carries the one codec chosen for the stream.
- Measured on the StreamPC (H.264 1080p60 12000 kbps by FFmpeg NVENC, concert footage restarted for
  each condition, one scene viewer and one director, 30 s by cycle counter, fork plus FFmpeg child):
  off 59.0 and 55.9 % of one core; 640x360 66.3 and 66.6; 854x480 73.5; 960x540 72.8; 1280x720
  86.8 at 2000 kbps and 82.6 at 4000. The director received 1875 to 1966 kbps at the 2000 setting
  and 3664 at 4000, against about 11,900 with the stream off. On a still picture the same sizes
  cost +4.7, +7.8, +8.9 and +16.8 points (repeatable to 0.2). Figures in RESULTS.md.
- **The viewer limit counts connections that receive video.** It counted every session, so
  directors, guests with video off, the Bridge's member-list connection and connections kept for
  90 seconds after leaving all used it up: Jin's room showed 10 connections, 3 watching, at a limit
  of 10. Every connection is now admitted, up to a cap of four times the limit plus 16, and the
  limit is applied in `applyPeerInitState` when a connection asks for video: if the limit's worth
  of others are already receiving it, that connection is sent neither video nor sound, a warning is
  logged and the app shows a message. It is not let in automatically when a place frees up.
  Sound-only connections are not counted.
- Seen live with the limit at 1: a viewer with `&novideo` did not count, the first video viewer got
  the stream, the second was refused, and the bar read "1 watching (3 connected)".
- Game Capture takes no part in VDO.Ninja's total room bitrate: a viewer's request for its own
  bitrate is answered "unsupported" (only video off and on are honoured), because the picture is
  encoded once, or twice with the smaller stream. Read from the source, not tested in a room.

### Stereo sender, viewer asking for six channels (31 Dec 2026, with the Bridge)

Measured for Jin's question to the Bridge. Fork, stereo Opus 256 with RED. A plain stereo viewer
got "Audio negotiated: Opus + RED" and 521 kbps of sound. A viewer with `stereo=4` got
"Audio negotiated: disabled" and no sound track at all. `webrtc_client.cpp` (the block ending in
that log line): VDO.Ninja's `stereo=4` rewrites the Opus answer at payload 111 to
`multiopus/48000/6`; a sender not configured for six channels accepts neither that nor RED or
plain Opus on a payload that no longer maps to `opus/48000/2`, so it sends no sound rather than
stereo that would be decoded as six channels. Original behaviour, unchanged by the fork.

### README

- `README.md` is the fork's own: what the fork is, what it changes, Windows only, no downloads. The
  original's download table, macOS and Linux sections and screenshots are gone. When moving to a new
  official version this file will conflict; keep the fork's.

## Known gaps

- vMix camera behaviour while vMix is running, and when it closes or changes size mid-stream.
- A real multi-input audio interface.
- Picture/sound sync over long streams; colour accuracy.
- Automated tests: all 24 suites pass on Windows (`tests-build.ps1` in the folder above the repository).
  `tests/test_main_window.cpp` was updated for the fork's settings name, tabbed pages and wording; each
  changed check is marked `Fork:`. It has not been run against the unchanged 0.2.71 source here.
- A two-hour stream held 60 fps; memory grows by about 13 MB an hour while live. Three copies side
  by side showed the unchanged 0.2.71 grows by the same amount, so the fork did not add it.
- Linux and macOS builds.

## Working on the fork

**Adding a change**

1. One purpose per commit. Say in the commit message what was wrong, what changed and how it was
   tested in the running app (the original project's `AGENTS.md` asks for real application testing
   to be described separately from builds).
2. Keep engine fixes out of `main_window.cpp` where possible, so they stay liftable.
3. Add or update the entry in this file in the same commit.

**Moving to a new official version**

1. `git fetch origin --tags` (reading only).
2. `git rebase --onto <new tag> v0.2.71 fork/main` on a copy of the branch.
3. Anything the developer has already fixed will conflict or become empty; drop that commit and
   note it here.
4. Build, then repeat the checks listed under each change.

**Offering a change to the original project**

`CONTRIBUTING.md` asks for a feature branch per change, tests where practical, a description of the
problem, the change and how it was validated, and a signed contributor licence agreement (`CLA.md`).
The agreement grants the maintainer broad, irrevocable rights to the contribution, including
relicensing; read it before signing. A pull request needs a GitHub fork under your own account.
A bug report with the evidence is a lighter first step for change 1.
