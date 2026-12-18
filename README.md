# Puffy

Puffy is an iPhone app for controlling a Puffco Peak Pro over Bluetooth. It's native, built for dark OLED screens, and needs no account or internet connection once it's installed.

It isn't on the App Store. You install it yourself with AltStore, SideStore or another sideloading tool. [Jump to installing](#installing).

> Puffy is an independent project. It isn't made, approved or supported by Puffco. It controls a heater, so read [Safety](#safety) before you use it.

<!-- SCREENSHOTS: add the images to docs/screenshots/, then uncomment.
<p>
  <img src="docs/screenshots/session.png" width="240" alt="Session screen with temperature, profiles and battery">
  <img src="docs/screenshots/heating.png" width="240" alt="A session heating up">
  <img src="docs/screenshots/curves.png" width="240" alt="Heat curves">
</p>
<p>
  <img src="docs/screenshots/live-activity.png" width="240" alt="Live Activity on the Lock Screen">
  <img src="docs/screenshots/history.png" width="240" alt="Session history">
  <img src="docs/screenshots/lights.png" width="240" alt="Light editor">
</p>
-->

## What you need

- **A Peak Pro.** Puffy is tested on a first-generation Peak Pro with firmware AW. Others may work but haven't been tried. Firmware older than AB and the Puffco Proxy aren't supported.
- **An iPhone with iOS 17 or later.** The layout also adapts to the iPhone Duo, open or closed.
- **An Apple Account** to sign the app. A free one works, with [some limits](#free-apple-accounts).

## Features

**Sessions**
- Live bowl temperature, time left and battery
- Start and stop, or add 10 °F (5 °C) or 10 seconds while it runs
- All four heat profiles, with name, temperature, time and lights

**Heat curves**
- Change the temperature over the course of a session by dragging points on a graph
- Watch the measured temperature against the plan
- Import and export in the same `curves.json` format as [puffsn0w](https://puffsn0w.terpscoops.com/)

**Live Activity**
- Temperature and time left on the Lock Screen and in the Dynamic Island
- Stop, add 5 seconds, or restart a finished session without opening the app

**Lights**
- A separate color for each light zone of a profile, with effects and a preview on the device
- Lantern, brightness and stealth mode

**History**
- Your sessions by week, month or year, with averages
- Includes sessions from the Peak Pro's own log, if your firmware offers it

**Battery and care**
- Charge, charge limit and estimated sessions left
- Reminders to clean or check parts after a number of sessions you choose
- A cleaning mode that warms the empty chamber for 30 seconds. Puffy stops it if the device heats more than it should.

**Connection**
- Reconnects by itself, and remembers more than one Peak Pro
- A demo mode, so you can look around without a device

## Installing

Pick one:

| | Computer needed | Good if |
|---|---|---|
| [AltStore Classic](#altstore-classic) | Yes, also to refresh | You have a Mac or PC at home that's often on |
| [SideStore](#sidestore) | Only for the first setup | You want to refresh on the iPhone itself |
| [iloader or Sideloadly](#directly-from-a-computer) | Yes, every time | You only want Puffy, with no store app |

Puffy doesn't work with **AltStore PAL**, which only installs apps notarized by Apple.

The source for AltStore and SideStore:

```
https://raw.githubusercontent.com/w2log/puffy/main/source.json
```

### AltStore Classic

1. Install AltStore Classic with the official guide for [Windows](https://faq.altstore.io/altstore-classic/how-to-install-altstore-windows) or [Mac](https://faq.altstore.io/altstore-classic/how-to-install-altstore-macos).
2. In AltStore, open the sources list, tap **+** and paste the source address above.
3. Open Puffy in the source and install it. If AltStore asks about app extensions, **keep them**. The Live Activity is one.

Puffy then shows up under My Apps, where you also get its updates.

### SideStore

1. Set up SideStore with its [official guide](https://docs.sidestore.io/docs/installation/prerequisites). You need a computer once.
2. In SideStore, open the sources list, tap **+** and paste the source address above.
3. Turn on the VPN that SideStore uses, then install Puffy. If it asks about app extensions, **keep them**.

> **Check this first (December 2026):** SideStore's guide uses a helper app called LocalDevVPN, which we couldn't find in the US App Store. If you can't get it, use AltStore Classic or the next option. Also avoid SideStore 0.6.4 and older, because signing in is broken there.

### Directly from a computer

1. Download the `.ipa` file from the [latest release](https://github.com/w2log/puffy/releases/latest).
2. Connect your iPhone with a cable and open [iloader](https://iloader.app) (Windows, Mac, Linux) or [Sideloadly](https://sideloadly.io) (Windows, Mac).
3. Sign in with your Apple Account, choose the `.ipa` and install it.

Only download these tools from their official sites, because you sign in to your Apple Account with them. Many people use a second Apple Account just for sideloading.

### Before the first launch

1. In **Settings > General > VPN & Device Management**, tap your Apple Account and trust it.
2. In **Settings > Privacy & Security**, turn on **Developer Mode**. The iPhone restarts.

If you already did this for AltStore or SideStore, you can skip it.

### Free Apple Accounts

Apple limits apps signed with a free account:

- They stop opening after 7 days unless you refresh them. Your data stays.
- You can have 3 sideloaded apps at a time, and AltStore or SideStore is one of them.
- You can register 10 App IDs a week. Puffy uses two, one for the app and one for the Live Activity.

A paid Apple Developer account raises the 7 days to a year.

## Connecting

1. Close the Puffco app. The Peak Pro only talks to one app at a time.
2. In Puffy, tap **Add your Peak Pro** and allow Bluetooth.
3. Hold the Peak Pro's button until it glows blue.
4. Pick it in the list and accept the pairing request.

From then on, Puffy connects whenever you open it.

**If it doesn't connect**
- Make sure the Puffco app is closed on every phone nearby.
- If Puffy says the Peak Pro no longer knows this iPhone, forget it in **Settings > Bluetooth** and add it again.
- If it still fails, tap **Copy log** and open an issue with the log. It never contains your serial number.

## Safety

Puffy checks these on every session, and no setting turns them off:

- Sessions run at 400 to 590 °F (204 to 310 °C) for 15 to 120 seconds. Cleaning is the only exception, at 300 to 350 °F for 30 seconds.
- It stops the session if the bowl reaches 600 °F, or if temperature readings stop arriving.
- It won't start below 12% battery or without a chamber.
- Reconnecting never starts the heater.

**Losing the connection doesn't stop the heater.** The Peak Pro keeps going until its own timer ends. To stop it right away, use the button on the device.

Don't leave a heating device alone, and keep it away from children and anything that burns. You use Puffy at your own risk, and it may affect your warranty.

## Privacy

Puffy has no account, ads or tracking, and makes no internet connections. Sessions, curves and settings stay on your iPhone unless you export them.

## Building it yourself

The repository has a folder for each platform:

| Folder | What's in it |
|---|---|
| `ios` | The iPhone app and its Live Activity |
| `PuffyKit` | The Swift package that talks to the Peak Pro. Shared by the Apple apps |
| `windows` | Puffy Companion for Windows and the Stream Deck plugin. See [its README](windows/README.md) |
| `docs`, `source.json` | The AltStore source and its images. They stay here, where AltStore looks for them |

For the iPhone app you need a Mac with Xcode and [XcodeGen](https://github.com/yonaskolb/XcodeGen).

```sh
cd ios
xcodegen
open Puffy.xcodeproj
```

Choose your team under Signing & Capabilities for both targets. The Simulator has no Bluetooth, so use the demo there. To run the tests:

```sh
cd PuffyKit && swift test
```

## Credits

Puffy's Bluetooth code is its own, but it wouldn't exist without the people who documented the protocol:

- [puffco-peak-control](https://github.com/magikh0e/puffco-peak-control)
- [puff-studio](https://github.com/SoyMilkIsOk/puff-studio) and [puffco-py](https://github.com/SoyMilkIsOk/puffco-py)

Puffco and Peak Pro are trademarks of their owner, and are only used here to say what Puffy works with.

## License

Puffy is released under the [MIT License](LICENSE).
