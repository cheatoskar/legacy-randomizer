# Legacy Randomizer on OpenTMF

State 2026-12-22, version 0.4.1. The randomizer builds as a native OpenTMF plugin (OpenTMF plugin ABI 1, DRAFT revision 2,
`third_party/opentmf/`, headers from commit 63c3628 of the OpenTMF repo). I tested against a stand-in host (below) and, since the
OpenTMF client loads plugins now, in the real client (start, TMX download, `play_map_file`, skip, stop, RACE_START after the countdown).
The Horizon Client build (`build.cmd`, x86) is unchanged.

## What it is

The same plugin code (`src/core`, `src/plugin` without `host_horizon.cpp`) behind a second seam:

| | Horizon Client | OpenTMF |
|---|---|---|
| Seam (`lr::Host`) | `host_horizon.cpp` | `host_opentmf.cpp` (`otmf_plugin_info`, `otmf_plugin_init`) |
| Exports | `HorizonPlugin_*` | only `otmf_plugin_info`, `otmf_plugin_init` |
| Platforms | Windows x86 | Windows x64, Android arm64, Linux x64 (`build-opentmf.sh`) |
| HTTP | WinINet | the host: `http_request` (https, the five TMX host names, shared budgets) |
| Images | Windows Imaging Component | stb_image (JPEG/PNG), `third_party/stb` |
| Files, time | Win32 | `std::filesystem` / C library (`LR_PORTABLE`) |
| Look | the host's `HorizonStyle` | the host's `OtmfStyle`: same tokens, same code path |

`LR_PORTABLE` is only defined by `build-opentmf.cmd`. Without it every file compiles to what it was before, so the Horizon build and its
tests (`build.cmd`, `build\test\core_test.exe`) are not touched.

I did not use the adapter `horizon_on_opentmf.h` of the Horizon Client: the randomizer already has its own seam, and OpenTMF's example
`plugin.json` for it says the same ("a new host_opentmf.cpp behind host.h"). The look comes from the host (`style()`, `ui_metrics()`),
the same fields the Horizon seam reads.

## How it talks to OpenTMF

- **TMX**: `lr::setHttpTransport` routes every request of `tmx.cpp` (`/trackrandom` as HEAD, `/api/tracks`, `/trackgbx/<id>`,
  `/trackshow/<id>/image/1`) to `OtmfHostApi::http_request`: `CALLBACK_ANY_THREAD` (the fetcher thread waits), no
  `FOLLOW_REDIRECTS` (the randomizer reads `Location` itself), screenshots with `LANE_MEDIA`, `max_body` 32 MiB. `HttpCancel` (Stop, shutdown)
  becomes `http_cancel(id)`; `http_cancel_all` runs at shutdown. Host names are the five TMX sites of `plugin.opentmf.json` `network.hosts`
  plus `docs.google.com`: the cheated-map list (the 100% TMX Project's Google Sheet, once per start, cached in the data folder) is fetched
  with `FOLLOW_REDIRECTS`, since Google redirects to a `*.googleusercontent.com` host that only OpenTMF may follow (PLUGIN-API 6.9,
  `REDIRECT_TARGETS`). The test host answers the sheet and checks the flag.
- **Load a map**: the plugin downloads the `.Challenge.Gbx` into `<data>/plugins/data/legacy-randomizer/maps/` and calls
  `play_map_file(path)`; leaving after a goal or skip is `return_to_menu`; events (`MAP_LOADED`, `RACE_START`, `FINISH`, `RACE_END`,
  `MENU_ENTERED`) through `subscribe`.
- **RACE_START**: OpenTMF sends it after the countdown (the original: at the start of the run). The run's clock starts with it, so the
  countdown is not counted. The plugin waits up to 8 s after MAP_LOADED (`Host::raceStartWaitMs`, 2 s on Horizon) and only then starts
  the map without it, which a host that never sends RACE_START needs. On OpenTMF that fallback is not hit in a normal run (no log line).
- **Environments**: `OtmfGameInfo.environments` (read only with `OTMF_HAS`) becomes `Host::availableEnvironments` (TMX id bits). The
  environment chips offer only those, and a run never asks TMX for any other (also with "none chosen": then one of the installed ones is
  picked per request). Without the field (older host) nothing changes. The log has "environments of this install: ...".
- **Save goal replays**: `save_replay(plugin, name)` (PLUGIN-API 6.12a: name without path and extension, only in END_RACE after a
  finished run; REPLAY_SAVED brings the full path). The plugin's Horizon-style name (`LegacyRandomizer/<stamp>_<id>_<medal>.Replay.Gbx`)
  is folded into `LegacyRandomizer_<stamp>_<id>_<medal>`. It waits for RACE_END before it leaves (OpenTMF sends RACE_END on TMNF/TMUF too,
  `Host::raceEndOnForever`). The option is on when the host has the function (off by default, as before), greyed out otherwise.
- **Skip finished maps**: OpenTMF writes its autosaves to `<data>/replays/Autosaves`, never into the game's user folder. The plugin reads both
  (`Host::ownAutosaveFolder`, derived from the data folder `<data>/plugins/data/<id>/`; the ABI has no field for it).
- **NOT_SUPPORTED** from `play_map_file` is about that map (its environment is not installed): the run takes the next one.
- **Games**: `game_info.variant` Nations = TMNF (TMNF-X), United = TMUF (TMUF-X). The Forever rules of the plugin stay (maps change in menus; solo
  only: hot seat and split screen count as "not solo").
- **UI**: `draw_menu` is the same pages, `draw_overlay` the same HUD windows. Textures through `create_texture_rgba`.
- Names in the plugin's UI texts that said "Horizon menu" / "Horizon Client" come from the host seam (`menuName()`, `hostName()`), unchanged on
  Horizon.

## Build

```
build-opentmf.cmd win        dist\opentmf\windows-x64\legacy_randomizer_plugin.dll + plugin.json + icon.png   (MSVC x64)
build-opentmf.cmd android    dist\opentmf\android-arm64\liblegacy_randomizer_plugin.so + plugin.json + icon.png (NDK, API 26, c++_static)
build-opentmf.cmd test       the stand-in host and both tests below
build-opentmf.cmd all
```

Android follows OpenTMF's ELF rules (`opentmf_imgui.h`): `-fvisibility=hidden`, `-Wl,--exclude-libs,ALL`, `-Wl,-Bsymbolic`, libc++ static,
only the two `otmf_*` symbols exported. Linux x64: `build-opentmf.sh [g++|clang++]` (same flags plus a linker version script, `-pthread`, `-ldl`; the test host is built for
Linux with `dlopen` in `test/opentmf/otmf_test_host.cpp`). Checked 2026-12-21 on Ubuntu 24.04 (WSL2, g++ 13 and clang++ 18): the
`.so` exports only the two `otmf_*` symbols, all host tests pass. `--united --envs 0x03` used to fail now and then (about 1 run in 4 to 6):
a mistake in the stand-in host, not in the plugin. Its TMX ignored the `environment=` filter and answered every pick with a Stadium map;
whenever the plugin drew Island it rejected 12 picks in a row and backed off (2, 5, 10, 20 s), and a few of those in a row ran past the
test's 30 s. The stand-in now answers with the environment that was asked for, like TMX does.

The release ZIPs (`legacy-randomizer-<version>-<platform>.zip`) and `SHA256SUMS.txt`: GitHub builds and tests all three platforms on
every pull request and adds them to the draft release ([release.md](release.md)). OpenTMF's index is made by TM Horizon's hub from the
published release, not here. On my PC:

```
python tools/opentmf_release.py pack --from windows-x64=dist\opentmf\windows-x64 --from android-arm64=dist\opentmf\android-arm64 --out build\packages
```

## Tests

`test/opentmf/otmf_test_host.cpp` is a stand-in for OpenTMF's host: the whole `OtmfHostApi` table, an ImGui context and allocator of its own
(the plugin DLL attaches to them like to OpenTMF's), a software rasteriser that draws the frames into PNGs, and a game that loads maps, sends
events and answers `return_to_menu`. **No network**: its HTTP functions answer from `test/opentmf/fixtures` (invented maps, made by
`make_fixtures.py`: API JSON, a header-only GBX with an embedded JPEG, a JPEG screenshot). It enforces what OpenTMF's spec says about HTTP: https, exact
host names, one API request at a time with a gap between starts (scaled to 120 ms here, 1000 ms in the real host), media lane only for `/trackshow/`.

- `otmf_test_host --plugin <dll>`: loads the shipped DLL with `LoadLibraryExW`, checks the exports and info, draws menu and overlay at three window sizes,
  feeds events (also truncated structs and NULL), `set_enabled`, shutdown, `FreeLibrary`.
- `otmf_test_host --embedded`: `host_opentmf.cpp` compiled into the test program (so it can press Start): a whole run on fake data: random pick,
  info, download, `play_map_file`, RACE_START only after a 3 s countdown (the clock must not run, no fallback line), a finish under the author time,
  `save_replay` (name rules, END_RACE only, REPLAY_SAVED), the plugin leaves and loads the next map, a skip with its hotkey, a finish that is not a
  goal, another goal, Stop, run saved, shutdown. Checks over every request the host served. Variants: `--united` (TMUF), `--united --envs 0x03`
  (only Stadium and Island installed: no request for another environment), `--united --old-host` (no `environments` field, no `save_replay`).
- `otmf_test_host --case <name>`: one awkward situation per process. `faults` (429, empty answer, empty map file), `offline`,
  `missing-environment` (`play_map_file` answers NOT_SUPPORTED for one map), `toggle` (switched off while a game-thread call is queued, which
  OpenTMF then drops), `manual-map` (another map without MENU_ENTERED, Resume), `unload` (shutdown while downloads hang), `bad-file-name`
  (an autosave whose name is not valid Unicode), `failed` (after an exception no worker goes on), `paused` (`actions_allowed` 0),
  `survival` (a skip that ends the run, a cut-off run recovered).

Results are in the report of the session that built this; run them yourself with `build-opentmf.cmd test` (the PNGs land in `build\opentmf-test\work\shots`).

## Not done / open

See `C:\Coding\_build\opentmf-handoff\randomizer-needs.md` (what the ABI still needs) and:

- A run on a real Android device (dlopen from the app folder is OpenTMF's open point 10).
- Real OpenTMF client (0.3.1 plugin host, `TMF_PLUGIN_SCRIPT`): run, countdown, skip, stop work. A finish (goal) cannot be driven by the
  script, so `save_replay` and REPLAY_SAVED are only tested against the stand-in host, not in the real client yet. The test install had all
  seven environments, so the restriction by installed environments is only tested against the stand-in host too.
