# Puffy Companion

A small Windows app that controls a Peak Pro over Bluetooth and sets up the Puffy Stream Deck plugin. Native C++20, no runtime to install.

The window (`puffy-companion.exe`) connects to a Peak Pro, shows the live temperature, starts and stops sessions, adds heat and time, picks profiles and sets their light colors, and cleans the chamber. Escape stops a session. `--demo` starts it with a simulated Peak.

## Installing

`PuffySetup.exe` installs for the current user, without administrator rights, into `%LOCALAPPDATA%\Programs\Puffy Companion`. It adds a Start menu shortcut and an entry in Apps & features, and can start Puffy with Windows. Running a newer setup updates the installed copy in place; it closes the running one first.

Closing the window keeps Puffy running in the notification area, so Stream Deck keeps working. Right-click its icon to stop a session, turn **Start with Windows** on or off, or quit. The icon turns orange while the Peak heats, and its tooltip shows the temperature and battery. Started with Windows, it waits there without opening the window. Only one copy runs at a time: starting it again shows the window.

The first time it opens on a PC with Stream Deck, it offers to install the plugin and to start with Windows. **Skip for now** or **Done** marks it finished. `puffy-companion.exe --setup` opens it again.

Uninstall from Apps & features. It removes the Stream Deck plugin too, and can also remove Puffy's settings and layouts. Puffy keys already on your Stream Deck stay until you delete them there. A profile still lent to cleaning keeps its backup, so it comes back on the next connection.

## Cleaning

**Clean** warms the empty chamber to 300, 325 or 350 °F for 30 seconds, like Puffy on iOS. It lends profile 4 for that and puts it back afterwards, with a backup in `%LOCALAPPDATA%\Puffy\backups` in case Puffy or Windows stops first. If the Peak heats more than 3 °F past the cleaning temperature, Puffy stops it. +10 °F is off while cleaning, also on Stream Deck. The Clean key starts one from Stream Deck; with no dialog to ask whether the chamber is empty, it takes a 2-second hold.

## Stream Deck

The build makes `dev.puffy.peak.streamDeckPlugin` next to the companion. **Add Puffy to Stream Deck** in the window opens it, and Stream Deck asks before installing.

The plugin (`puffy-plugin.exe`) never talks to the Peak. Every press goes to the companion over a named pipe only the current Windows user can open, so the companion's safety rules cover the Stream Deck too.

| Action | What it does |
|---|---|
| Start / Stop (key) | Hold to start a profile. Any press while heating stops at once |
| Profile (key) | Selects one of the four profiles. Shows its colors, temperature and time |
| +10 °F, +10 s (keys) | Only while heating |
| Clean (key) | Hold 2 seconds to clean the empty chamber at 300, 325 or 350 °F (picked in its settings). Any press while cleaning stops. Says when it's done |
| Battery (key) | Battery level, charging and time to full, or about how many sessions are left. Press to open the companion |
| Session (dial) | Turn to pick a profile; it never heats. Hold to start. Push, or tap the screen, to stop |
| Boost (dial) | While heating: push for +10 °F, turn right for +10 s. A fast spin adds time once |
| Status (dial) | Bowl temperature, state and battery. Push to open the companion |
| Clean (dial) | Turn to choose 300, 325 or 350 °F. Hold 2 seconds to clean. Push, or tap the screen, to stop |

**Layout…** in the window opens the layout builder: pick a Stream Deck model (the ones in your Stream Deck profiles come first), click keys and dials to change them, then **Add to Stream Deck**. It writes a `.streamDeckProfile` and Stream Deck asks before importing it. Layouts are kept per model in `%LOCALAPPDATA%\Puffy\layouts.ini`.

`tools/make_icons.py` draws the plugin's icons (needs Pillow).

## Layout

The code is in [`windows`](../windows).

| Folder | What's in it |
|---|---|
| `src/protocol` | Lorax framing and unlock, device fields, models and CBOR. Ported from `PuffyKit/Sources/PuffyKit/Protocol` and `Device/Models.swift` |
| `src/transport` | `LoraxClient` (one request at a time, urgent commands first), `BleLink` (C++/WinRT) and `SimulatedPeak` for the demo and tests |
| `src/device` | `PeakPro`, the device model. Polls the Peak and enforces every safety rule: temperature and time limits, the 600 °F cutoff, stopping when readings are lost, confirmed stops |
| `src/device/lights.cpp` | Profile lights: zones, themes and both ways the Peak stores them |
| `src/device/cleaning.cpp` | Cleaning: borrowing profile 4, watching the heater, and putting the profile back |
| `src/ipc` | The named pipe between the companion and the plugin |
| `src/deck` | The layout builder: device shapes, layouts and the Stream Deck profile file (a small zip writer) |
| `app` | The window, plain Win32 drawn with GDI, and its side of the plugin link. `system.cpp` handles starting with Windows, the Start menu and Apps & features; `setup.cpp` is the installer |
| `streamdeck` | The plugin: `plugin.cpp`, its manifest, settings page, dial layout and icons |
| `tools/probe.cpp` | `puffy-probe`, a read-only command-line tool for trying a real Peak Pro |
| `tests` | Ports of PuffyKit's protocol tests, plus client tests against a fake Peak |

## Building

You need Visual Studio 2022 or its Build Tools, with the C++ workload and a Windows 10/11 SDK. In a Developer PowerShell, from the `windows` folder:

```powershell
cd windows
```

```powershell
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
```

```powershell
cmake --build build
```

```powershell
build\puffy-tests.exe
```

The build ends with `build\PuffySetup.exe`, which carries the companion and the plugin. `windows/tools/make_icons.py` also draws the app and notification icons in `windows/app`.

## Releasing

[`.github/workflows/windows-release.yml`](../.github/workflows/windows-release.yml) builds and tests on GitHub, then publishes a release with `PuffySetup.exe`, `puffy-companion.exe`, the Stream Deck plugin and their SHA-256 sums. Raise the version in `windows/CMakeLists.txt` (and `PUFFY_PLUGIN_VERSION` if the plugin changed), commit, then push a tag that matches it:

```powershell
git tag windows-v0.3.4
```

```powershell
git push origin windows-v0.3.4
```

The workflow stops if the tag and `CMakeLists.txt` disagree. Run it by hand from the Actions tab to build without releasing; the files are then kept as a workflow artifact.

## Trying it on a Peak Pro

Disconnect the Peak Pro from Puffy and Puffco's app first. It only talks to one device at a time.

```powershell
build\puffy-probe.exe scan
```

```powershell
build\puffy-probe.exe info AA:BB:CC:DD:EE:FF
```

`info` pairs with the Peak Pro if Windows hasn't yet, then reads its firmware, battery, state and the four profiles. It never writes anything.
