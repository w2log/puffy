<div align="center">

<img src="docs/icon.png" width="120" alt="Puffy icon">

# Puffy

**Unofficial, cross-platform companion apps for Bluetooth-enabled Puffco devices, such as the Peak Pro and Proxy.**

[iPhone](docs/ios.md) · [Windows](docs/windows.md) · [Stream Deck](#stream-deck) · [Privacy](#privacy)

</div>

> [!IMPORTANT]
> **Puffy is an independent project. It is not an official Puffco app.**
>
> It isn't made, approved, sponsored or supported by Puffco, and nobody working on it represents Puffco.

<div align="center">

<img src="docs/screenshots/iphone.webp" width="330" alt="Puffy on iPhone, showing the temperature, profiles and battery">
&nbsp;&nbsp;
<img src="docs/screenshots/windows.png" width="334" alt="Puffy Companion on Windows, showing the temperature and four profiles">

</div>

## Supported platforms

| Platform | Status |
|---|---|
| **iPhone** | [Install with AltStore or SideStore](docs/ios.md#installing) |
| **Windows** | [Download](https://github.com/w2log/puffy/releases/latest) · Build |
| **Stream Deck** | Included with the Windows app |
| **Mac** | Planned |
| **Android** | Planned |

## Supported devices

| Device | Status |
|---|---|
| Peak Pro, first generation | Tested with firmware AW. Older than AB isn't supported. |
| Peak Pro, second generation | Should work, not tested yet |
| Proxy | Supported, not tested yet |

**Have one of the untested devices?** [Open an issue](https://github.com/w2log/puffy/issues) and say how it went.

## Stream Deck

Control your Peak from a Stream Deck. The plugin comes with the Windows app.

<div align="center">

<img src="docs/screenshots/streamdeck.png" width="239" alt="Puffy on a Stream Deck +, showing the battery, cleaning and the Main profile">

</div>

- Hold a key to start a profile, press it again to stop
- Keys for each profile, +10 °F, +10 s, cleaning and the battery
- On Stream Deck +, dials to pick a profile, boost, check the status or clean
- A layout builder that makes a ready-made Stream Deck profile for your model

[See the full list of keys and dials](docs/windows.md#stream-deck)

## Privacy

No account, no ads, no tracking. Your sessions, profiles and settings stay on your devices.

- **iPhone:** never connects to the internet.
- **Windows:** only connects to GitHub, to check for and download updates. You can [turn that off](docs/windows.md#config-file).

## Credits

Puffy has its own Bluetooth code, but it wouldn't exist without the people who documented the protocol:

- [Puffco-Reverse-Engineering-Writeup](https://github.com/Fr0st3h/Puffco-Reverse-Engineering-Writeup)
- [puffco-peak-control](https://github.com/magikh0e/puffco-peak-control)
- [puff-studio](https://github.com/SoyMilkIsOk/puff-studio) and [puffco-py](https://github.com/SoyMilkIsOk/puffco-py)

Puffco, Peak Pro and Proxy are trademarks of their owner, and are only used here to say what Puffy works with.

## License

Puffy is released under the [MIT License](LICENSE).
