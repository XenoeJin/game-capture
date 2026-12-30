# Game Capture (unofficial fork)

> **This is an unofficial personal fork** of [steveseguin/game-capture](https://github.com/steveseguin/game-capture), based on version 0.2.71. It is not made, tested or supported by the original author. For the official app, its downloads for Windows, macOS and Linux, and its help, go to the original project.

Game Capture is a free, open-source Windows app that sends a game, an app window, a camera or a Spout2 source to **VDO.Ninja and OBS**, with hardware encoding and a shareable viewer link. This fork keeps all of that and changes the interface and the sound handling for studio use.

**Windows only.** The macOS and Linux versions of the original have not been built or tried from this fork.

![The fork's Stream tab: presets, source list, live preview, destination and the bottom bar with level meter, mute and Go live](docs/fork-screenshot.png)

*The Stream tab, receiving colour bars from OBS over Spout2.*

## What this fork changes

- **Tabbed layout** (Stream, Video, Audio, Network, Statistics) with a fixed bottom bar for status, level meter, mute and Go Live.
- **Live preview** drawn by the graphics card at the source's full frame rate, before and during the stream, with a tick box to turn it off.
- **Level meters** on a -60 to 0 dBFS scale with OBS's colour points, peak hold and a clip marker; they run while idle.
- **Input routing:** choose which inputs of a multi-input device feed each sent channel, with a level per input, changeable while live. Automatic sends inputs 1 and 2.
- **Presets as buttons:** two built-in presets plus your own saved ones.
- **Sound bitrate list** with common values; stereo defaults to 160 kbps.
- **Fixes:** a crash on repeated go-live with the NVIDIA H.264 encoder; DirectShow-only cameras (such as the OBS Virtual Camera) and each camera's own sizes and rates; the app's own windows left out of the window list.
- **Plain wording** for the route to viewers, statistics and prompts; a warning before quitting while live.
- **Installs beside the official app:** its own name ("Game Capture Fork"), settings, data folder, firewall rule and setup program, so both can be installed and used on the same PC.

The full record, with the reason for each change and how it was tested, is in [FORK-CHANGES.md](FORK-CHANGES.md).

## Getting it

There are no downloads here. Build it from source on Windows:

- The CMake project is in `native-qt/` (C++20, Qt 6, Visual Studio's compiler, Ninja). The original [build and validation guide](docs/developer-guide.md) applies.
- `native-qt/fork-installer.nsi` builds the fork's setup program (needs NSIS). It installs to `Program Files\Game Capture Fork` and does not touch an installed official Game Capture.

## Using it

1. Open the app, choose a source on the Video tab and the sound on the Audio tab.
2. On the Stream tab, enter a stream ID or paste a VDO.Ninja link, then press **Go live**.
3. Share the viewer link the app shows, or open it in OBS.

The original guides still apply to the parts this fork does not change:

- [Windows setup and troubleshooting](docs/windows-guide.md)
- [Transparency setup](https://steveseguin.github.io/game-capture/transparency-guide/)
- [Encoder settings guide](https://steveseguin.github.io/game-capture/encoder-guide/) · [Default policy](docs/streaming-defaults.md)
- [Local control API](docs/local-control-api.md) · [MCP setup](docs/ai-control.md)

Their screenshots show the original layout, so controls may sit on a different tab here.

## Problems and questions

This is a personal fork and comes without support. Please do not report problems with this fork to the original project. If the same problem also happens in the official app, it belongs with the [original project](https://github.com/steveseguin/game-capture/issues).

## Licence

AGPL-3.0, the same as the original; see [LICENSE](LICENSE). The original author's copyright notices are unchanged. Game Capture is by Steve Seguin.
