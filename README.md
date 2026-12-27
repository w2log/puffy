# Puffy

Unofficial apps for controlling a Puffco Peak Pro over Bluetooth: an iPhone app, and a Windows app with a Stream Deck plugin. They're native, need no account, and collect no data.

> Puffy is an independent project. It isn't made, approved or supported by Puffco. It controls a heater, so read [Safety](#safety) before you use it.

| | What it is | Get it |
|---|---|---|
| **iPhone** | The full app: sessions, profiles, heat curves, lights, history, Live Activity, cleaning | [Install with AltStore or SideStore](docs/ios.md#installing) |
| **Windows** | Puffy Companion: sessions, profiles, colors and cleaning from your PC, in the notification area | `PuffySetup.exe` from [Releases](https://github.com/w2log/puffy/releases) |
| **Stream Deck** | Keys and dials for Puffy Companion | Set up by Puffy Companion |
| **Mac** | Planned | |

All of them are tested on a first-generation Peak Pro with firmware AW. Firmware older than AB isn't supported.

**Looking for testers.** The Puffco Proxy and the second-generation Peak Pro use the same Bluetooth protocol, but nobody has tried Puffy on them yet. If you have one, [open an issue](https://github.com/w2log/puffy/issues) and say how it went.

## iPhone

A native app for iOS 17 and later, built for dark OLED screens.

- Live temperature, time left and battery. Start, stop, add heat or time.
- All four profiles on the device, plus more kept on your iPhone
- Heat curves that change the temperature during a session
- Light colors per zone, and a theme editor
- The Lock Screen and Dynamic Island show the session, with buttons to stop or add time
- Session history, battery care and cleaning

It isn't on the App Store. [Installing, features and building](docs/ios.md).

## Windows and Stream Deck

Puffy Companion is a small native Windows app, written in C++. It shows the live temperature, starts and stops sessions, picks profiles, sets their colors and cleans the chamber. It waits in the notification area and can start with Windows.

It also sets up the Puffy plugin for Stream Deck:

- Hold a key to start a profile, press it again to stop
- Keys for each profile, +10 °F, +10 s, cleaning and the battery
- On Stream Deck +, dials to pick a profile, boost, check the status or clean
- A layout builder that makes a ready-made Stream Deck profile for your model

The plugin only talks to Puffy Companion, which keeps every safety check. [Installing, the full list of keys and building](docs/windows.md).

## Safety

The Peak Pro gets very hot, very fast.

- Never leave it unattended while it heats.
- Don't overuse it. Let it cool down between sessions.
- Keep it away from children and anything flammable.

Losing the connection or closing Puffy doesn't stop a session that's already running. To stop it right away, use the button on the device.

You use Puffy at your own risk, and it may affect your warranty.

## Privacy

No tracking, no ads, no data collection, no telemetry. Puffy has no account, and your sessions, profiles and settings stay on your device.

Puffy Companion checks GitHub for updates, and sends nothing about you or your Peak when it does. You can turn that off in its [config file](docs/windows.md#config-file). If a future feature needs the internet, it will follow this same policy.

## Repository

| Folder | What's in it |
|---|---|
| [`ios`](ios) | The iPhone app and its Live Activity |
| [`PuffyKit`](PuffyKit) | The Swift package that talks to the Peak Pro, shared by the Apple apps |
| [`windows`](windows) | Puffy Companion and the Stream Deck plugin, in C++ |
| [`docs`](docs) | The guides for each platform ([iPhone](docs/ios.md), [Windows and Stream Deck](docs/windows.md)), plus the icon and screenshots |
| `source.json` | The AltStore source. altstore.tl8.org redirects here, so it stays at this path |

## Credits

Puffy's Bluetooth code is its own, but it wouldn't exist without the people who documented the protocol:

- [puffco-peak-control](https://github.com/magikh0e/puffco-peak-control)
- [puff-studio](https://github.com/SoyMilkIsOk/puff-studio) and [puffco-py](https://github.com/SoyMilkIsOk/puffco-py)

Puffco and Peak Pro are trademarks of their owner, and are only used here to say what Puffy works with.

## License

Puffy is released under the [MIT License](LICENSE).
