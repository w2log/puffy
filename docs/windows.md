# Puffy Companion

A small Windows app that controls a Peak Pro over Bluetooth and sets up the Puffy Stream Deck plugin. Native C++20, no runtime to install.

The window (`puffy-companion.exe`) connects to a Peak Pro, shows the live temperature, starts and stops sessions, adds heat and time, picks profiles and sets their light colors, and cleans the chamber. Escape stops a session. `--demo` starts it with a simulated Peak.

**Edit** on a profile changes its name, temperature, time, vapor control and boost (type a number, or use − and +), with the same limits as Puffy on iPhone: 400 to 590 °F, 15 to 120 seconds, and a boost of up to +36 °F and +60 seconds that keeps the session at 590 °F or below. Extreme vapor control is offered with a 3DXL chamber. **Save to Device** writes the changes to the Peak; **Save as New** keeps the edited profile on this PC instead, with the Peak's lights, and leaves the Peak as it is. **Settings** renames the Peak, changes stealth mode, the lantern and its color, brightness and the charge limit, and shows its chamber, lifetime dabs, firmware (letters and build) and serial number. Nothing on the Peak changes while it heats.

## Installing

`PuffySetup.exe` installs for the current user, without administrator rights, into `%LOCALAPPDATA%\Programs\Puffy Companion`. It adds a Start menu shortcut and an entry in Apps & features, and can start Puffy with Windows. Running a newer setup updates the installed copy in place; it closes the running one first.

Closing the window keeps Puffy running in the notification area, so Stream Deck keeps working. Right-click its icon to stop a session, turn **Start with Windows** on or off, or quit. The icon turns orange while the Peak heats, and its tooltip shows the temperature and battery. Started with Windows, it waits there without opening the window. Only one copy runs at a time: starting it again shows the window.

The first time it opens on a PC with Stream Deck, it offers to install the plugin and to start with Windows. **Skip for now** or **Done** marks it finished. `puffy-companion.exe --setup` opens it again.

Uninstall from Apps & features. It removes the Stream Deck plugin too, and can also remove Puffy's settings and layouts. Puffy keys already on your Stream Deck stay until you delete them there. A profile still lent to cleaning keeps its backup, so it comes back on the next connection.

## Cleaning

**Clean** warms the empty chamber to 300, 325 or 350 °F for 30 seconds, like Puffy on iOS. It lends profile 4 for that and puts it back afterwards, with a backup in `%LOCALAPPDATA%\Puffy\backups` in case Puffy or Windows stops first. If the Peak heats more than 3 °F past the cleaning temperature, Puffy stops it. +10 °F is off while cleaning, also on Stream Deck. The Clean key starts one from Stream Deck; with no dialog to ask whether the chamber is empty, it takes a 2-second hold.

## Updates

Puffy Companion checks GitHub for a new version half a minute after it starts, then once a day. By default it updates itself: it downloads `PuffySetup.exe`, checks it against the SHA-256 GitHub lists for it, and installs it when the window is closed and nothing has been used for 5 minutes. It then starts again in the notification area. It never installs while the Peak heats or cleans, or while profiles are moving to or from a phone. If an update fails, the old version starts again and Puffy doesn't retry that one by itself.

**Settings**, then **Puffy ›**, shows the version, checks right away and installs without waiting. `mode` in the config file turns this into a notification only, or off. The check sends GitHub nothing about you, your PC or your Peak, though GitHub sees your IP address, like any website. The downloads aren't code-signed, so the checksum proves the file is the one on GitHub, not who made it.

`puffy-companion.exe` on its own, without installing, only says when there's an update. Version 0.4.0 and older don't check, so install the next one by hand. Stream Deck still asks before it updates the plugin.

## Config file

**Settings**, **Puffy ›**, **Edit config file** opens `%LOCALAPPDATA%\Puffy\config.ini`. Puffy uses changes as soon as the file is saved, and lists any line it can't use on that same page. Delete a line to get its default back.

| Section | Setting | Default | What it does |
|---|---|---|---|
| `polling` | `default` | 1000 | Milliseconds between reads while connected and not heating, 500 to 5000 |
| | `idle` | 1000 | The same once Puffy and the Peak haven't been used for a while, 500 to 5000 |
| | `idle_after` | 60 | How long that while is, in seconds, 10 to 3600 |
| | `heating` | 300 | Milliseconds between reads while heating, 200 to 500 |
| | `battery` | 3 | Seconds between battery reads, 1 to 600 |
| | `device_settings` | 30 | Seconds between reads of the lights, charge limit and other settings, 10 to 3600 |
| `connection` | `reconnect` | 3 | Seconds between tries when the Peak is out of reach, 1 to 300 |
| | `search` | 6 | Seconds **Find Peak** searches, 3 to 30 |
| `updates` | `mode` | automatic | `automatic`, `notify` or `off` |
| | `check_every` | 24 | Hours between checks, 1 to 720 |
| `window` | `close_button` | hide | `hide` keeps Puffy in the notification area, `quit` closes it |
| `notifications` | `cleaning_done` | on | Says when cleaning is done, `on` or `off` |

The polling limits are there for safety: Puffy can only watch a session started on the Peak itself once a read has noticed it. The temperature and time limits and the 600 °F cutoff can't be changed here.

## Saved profiles

**Saved ›** in the window, or **Saved profiles** when no Peak is connected, lists profiles kept on this PC in `%LOCALAPPDATA%\Puffy\profiles.json`, in the same format as Puffy on iPhone. **Put on Peak** replaces one of the four profiles on the device with it: name, temperature, time, vapor control, boost and lights, with the same limits as everything else. Click one to edit it here: **Save** changes it, and **Save as New** keeps the edited one as another saved profile, with a new ID.

Moving profiles to or from the iPhone needs a version of Puffy for iPhone newer than 0.6.2.

**Get from phone** receives them from Puffy on iPhone. There, open **Profiles** and tap **Send to PC**. The PC finds the iPhone over Bluetooth with no pairing, both screens show a 4-digit code, and once you tap **Send** on the iPhone the profiles come over encrypted with a key made for that one exchange. Profiles outside the limits are skipped, and a profile with the same ID as one already here replaces it.

**Send to phone** goes the other way. Choose the profiles, then on the iPhone open **Profiles** and tap **Get from PC**. Both screens show a 4-digit code, and nothing goes until you click **Send** on the PC. The iPhone then lists what arrived and keeps it only when you tap **Keep** there too. The iPhone skips profiles outside its limits too. Bluetooth is only used while one of these is under way.

How the exchange works is described in `windows/src/transfer/transfer.h`; the iPhone app has the other half, and both are tested against the same vectors.

## Stream Deck

The build makes `dev.puffy.peak.streamDeckPlugin` next to the companion. The Stream Deck group in **Settings** shows whether Stream Deck is running, the plugin's version, whether the plugin is connected, and the Stream Decks plugged in. **Install plugin** (or **Update** or **Reinstall**) there opens the plugin file, and Stream Deck asks before installing.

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

**Layout editor** in **Settings** opens the layout builder: pick a Stream Deck model (the ones in your Stream Deck profiles come first), click keys and dials to change them, then **Add to Stream Deck**. It writes a `.streamDeckProfile` and Stream Deck asks before importing it. Layouts are kept per model in `%LOCALAPPDATA%\Puffy\layouts.ini`.

`tools/make_icons.py` draws the plugin's icons (needs Pillow).

## Layout

The code is in [`windows`](../windows).

| Folder | What's in it |
|---|---|
| `src/protocol` | Lorax framing and unlock, device fields, models and CBOR. Ported from `PuffyKit/Sources/PuffyKit/Protocol` and `Device/Models.swift` |
| `src/transport` | `LoraxClient` (one request at a time, urgent commands first), `BleLink` (C++/WinRT) and `SimulatedPeak` for the demo and tests |
| `src/device` | `PeakPro`, the device model. Polls the Peak and enforces every safety rule: temperature and time limits, the 600 °F cutoff, stopping when readings are lost, confirmed stops |
| `src/device/lights.cpp` | Profile lights: zones, themes and both ways the Peak stores them |
| `src/transfer` | Moving profiles to and from Puffy on iPhone: the exchange both ways and its crypto (BCrypt), the Bluetooth link to the iPhone, and `profiles.json` |
| `src/device/cleaning.cpp` | Cleaning: borrowing profile 4, watching the heater, and putting the profile back |
| `src/config` | Reading `config.ini` |
| `src/update` | Finding a newer release on GitHub and checking its setup |
| `src/ipc` | The named pipe between the companion and the plugin |
| `src/deck` | The layout builder: device shapes, layouts and the Stream Deck profile file (a small zip writer) |
| `app` | The window, plain Win32 drawn with GDI, and its side of the plugin link. `system.cpp` handles starting with Windows, the Start menu and Apps & features; `setup.cpp` is the installer, and `updater.cpp` downloads updates |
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
git tag windows-v0.4.0
```

```powershell
git push origin windows-v0.4.0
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
