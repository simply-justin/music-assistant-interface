# Testing

Every part of the panel except the board drivers can be tested on a PC. The simulator runs the same core and the same screens as the firmware; only the display driver, Wi-Fi chip and backlight are replaced by stand-ins.

If you have not built anything yet, start with [Getting started](getting-started.md).

## Ways to test

| What it proves | Command |
|---|---|
| Unit and integration tests | `ctest --test-dir test/host/build --output-on-failure` |
| End-to-end tests | `ctest --test-dir test/sim/build --output-on-failure` |
| The panel with mock data; safe to tap anything | `test/sim/build/music_panel_sim` |
| The panel against your server; taps are real | `test/sim/build/music_panel_sim --live test/host/server.env` |
| First-time setup from the start | `test/sim/build/music_panel_sim --setup [--live test/host/server.env]` |
| Every screen rendered to images, without a window | `test/sim/build/music_panel_sim --shots <dir>` |
| The core without a UI, driven by typed commands | `test/host/build/panel_cli test/host/server.env` (or `--mock`) |
| The firmware compiles for the ESP32-P4 | `idf.py build` |

All options are described in [Configuration](configuration.md).

## Automated tests

Three levels, each with its own executable. Every test prints `ok` or `FAIL` with its name, failed checks show their file and line, and the process exits with 1 when anything failed.

| Level | Executable | Covers | Runs in |
|---|---|---|---|
| Unit | `test/host/build/unit_tests` | Pure functions and single classes: dedupe, title parsing, search session, protocol session, JSON parsing, artwork URLs and scaling, backoff, display text, translations | Milliseconds |
| Integration | `test/host/build/integration_tests` | The whole core, every feature, against the mock server and fake platform: connecting, speaker choice, search, queue, playlists, grouping, setup, settings, reconnecting | Under a second |
| End-to-end | `test/sim/build/panel_e2e` | The real UI and core, headless, operated by simulated touch: navigation, scrolling, the speaker picker, search by typing and recent searches, playing a favourite and a playlist from a song, seeking, dragging in the queue, the song menu, adding to a playlist, the Library tabs, clearing up next, the sleep timer and sleep screen, taps on a gliding list, updates, switching language, and the full first-time setup | About a minute |

The unit and integration tests are built with AddressSanitizer and UndefinedBehaviorSanitizer, so memory errors and undefined behaviour fail them.

### Writing a test

Tests use the small harness in `test/host/check.hpp`:

```cpp
TEST(selected_speaker_is_remembered) {
    Panel p;                                   // integration: App on the mock server
    p.send(app::cmd::SelectPlayer{"kitchen"});
    CHECK(p.settings.get("player") == "kitchen");
}
```

End-to-end scenarios find things by their visible text and act through LVGL's input device, so they test what a person sees and touches:

```cpp
TEST(speaker_button_switches_the_speaker) {
    CHECK(tap(ui::icon::speaker));
    CHECK(tap("Kitchen"));
    CHECK(g_panel->settings.get("player") == "kitchen");
}
```

Scenarios named `setup_*` start from a panel that was never set up; `panel_e2e --setup` runs them, because the UI starts only once per process.

`panel_e2e --crawl` presses, and holds, every control on every screen, sheet and settings page (about 600 presses). Run it in a sanitizer build (`-DPANEL_SANITIZE=ON`) to find crashes and memory errors. With `PANEL_CRAWL_COMMANDS=<file>` it also writes every command it sent with its arguments, one per line, to check against the server's `/api-docs/commands.json`. It takes about ten minutes under the sanitizer.

### Continuous integration

`.github/workflows/ci.yml` runs on every push and pull request:

| Job | Does |
|---|---|
| Unit and integration tests | Builds with sanitizers and runs both levels |
| End-to-end tests | Builds the simulator, runs the scenarios, and uploads a screenshot of every screen as a build artifact |
| Firmware build | Builds the firmware for the ESP32-P4 with ESP-IDF 5.5.6 |

The unit and integration job also runs `test/tools/contrast.py`, which reads the colour tokens from `components/ui/theme.cpp` and fails when any pair drops below WCAG 2.2 AA.

The PC builds do not need ESP-IDF in CI: they take cJSON straight from its repository (`-DCJSON_DIR=<path>`).

### Screenshots

`--shots <dir>` walks through every screen and overlay and writes one `.ppm` image per screen. It also runs two automatic checks and prints their results:

- **Windowed list:** opens a 400-song playlist, scrolls to the end, and reports how many row objects exist (about 15).
- **Speaker row tap test:** checks that the name, the status line and empty space in a speaker row all hit the same row. It prints `PASS` or `FAIL`.

With `--setup`, it captures each setup step instead, including the error states.

### Command-line client

`panel_cli` runs the same core as the panel without any screen, which makes it the quickest way to try one command against a real server. Type `help` for the list. The main commands are:

| Command | Does |
|---|---|
| `s <text>` | Search everywhere; results are numbered |
| `play <n>`, `add <n>`, `next <n>` | Play result *n*, add it to the end of the queue, or play it next |
| `pp`, `n`, `p` | Play/pause, next, previous |
| `speakers`, `use <n>` | List speakers, select speaker *n* |
| `vol <0-100>`, `gvol <0-100>` | Speaker volume, group volume |
| `q`, `rm <n>`, `clear` | Show the queue, remove item *n*, clear upcoming items |
| `pl`, `plsongs <p>` | List playlists, list a playlist's songs |
| `lang en\|nl` | Switch language |

## Manual test checklist

Use the simulator with mock data unless a step says otherwise.

### Home

- [ ] Tapping a favourite tile plays it.
- [ ] Holding a favourite tile opens a preview with Play, Play next, Add to queue and Remove.
- [ ] **See all** opens the Library.
- [ ] The speaker icon in the player bar opens the speaker list. Choosing a speaker makes it the target for everything.
- [ ] **Play on more speakers**, below the list, groups speakers. It only offers speakers that Music Assistant can group.

### Search

- [ ] After a search, the empty field shows **Recent searches**; a chip searches again.

- [ ] While typing, library results appear first with "From your library, still searching everywhere…", then the full results.
- [ ] A recording available from several sources shows once, with a "+2 sources" tag. The grey letter shows where it will play from.
- [ ] Chips filter by media type, never by service.
- [ ] **123** and **ABC** switch the keyboard layout.
- [ ] The **…** menu on a song offers Play now, Play next, Add to queue, Add to playlist, Favourite and Play from.

### Now Playing

- [ ] The background colour follows the artwork.
- [ ] Dragging the progress line in the player bar seeks; shuffle, repeat, volume and favourite all work.
- [ ] The moon button sets a sleep timer ("Stops in 30 min"); the music pauses when it runs out.
- [ ] The volume sheet stays open while you use it and closes 4 s after you let go.
- [ ] For radio, seek, skip and shuffle are hidden; a LIVE tag and a stop button appear instead.

### Queue

- [ ] Tapping a song plays it; **×** removes it; the handle on the right drags it to another place; holding offers Play next, Move up and Move down.
- [ ] Switching to another speaker while music plays offers **Move** in a toast; it takes the queue along.
- [ ] Adding a song that is already queued shows "is already in the queue" with **Add again**.
- [ ] After adding a song, the toast offers **Undo**.
- [ ] **Clear** asks for confirmation, then removes everything after the current song. The music keeps playing.

### Library

- [ ] The tabs are Favourites, Playlists, Albums, Artists, Tracks and Radio.
- [ ] A playlist offers Play, Shuffle and Favourite. Tapping a song plays the playlist from that song on.
- [ ] An artist shows their albums above the songs.
- [ ] Scrolling a long playlist stays where it is when the song changes.
- [ ] **Edit** appears only on playlists you can change. In edit mode, **×** removes a song and **Delete playlist** asks for confirmation.

### Settings

- [ ] **Appearance:** theme, accent, corner style and Reduce motion apply immediately.
- [ ] **Screen & night mode:** brightness, dim after, night schedule and **Preview dimmed screen** work. Leaving the window alone for the dim-after time shows the clock; a click wakes it.
- [ ] **Music Assistant:** shows the server, its version, your services and their status, and the preferred-source order.
- [ ] **Language:** English and Nederlands switch instantly.
- [ ] **About & diagnostics:** the frame-rate counter and touch dots can be switched on.

### Setup (`--setup`)

- [ ] A wrong Wi-Fi password shows an error; `music` connects.
- [ ] The server is found automatically. A wrong typed address shows "Nothing answered".
- [ ] Sign-in shows a QR code; the simulated phone sends the token after about three seconds.
- [ ] Choosing a speaker and finishing leads to Home.

### Connection loss (`--live`)

- [ ] Stop Music Assistant, or disconnect the network, for a moment. Home shows "Can't reach Music Assistant" with **Retry**.
- [ ] The panel reconnects by itself, waiting 1, 2, 4… up to 30 seconds between attempts, and reloads its data.

## Reporting a problem

A useful report includes:

1. The screen and what you tapped.
2. What you expected and what happened instead.
3. A screenshot of the simulator window.
4. For stutter or timing problems, the frame rate: switch on the counter in **Settings › About & diagnostics** first.

## What a PC cannot test

Touch feel, scrolling smoothness, frame rate and memory use on the ESP32-P4, the Wi-Fi chip, the backlight and the hardware JPEG decoder. These are checked on the device: the serial log prints a heap line every 30 s.
