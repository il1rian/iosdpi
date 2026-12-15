<div align="center">

![iosdpi](docs/iosdpi_banner.svg)

**DPI circumvention for iPhone and iPad**

**English** · [Русский](docs/README.ru.md) · [Türkçe](docs/README.tr.md) · [简体中文](docs/README.zh-Hans.md)

[**↓ Get iosdpi**](https://github.com/il1rian/iosdpi/releases) &nbsp; · &nbsp; [Installation guide](docs/INSTALL.md) &nbsp; · &nbsp; [Troubleshooting](docs/TROUBLESHOOTING.md)

</div>

iosdpi helps bypass website blocks that use deep packet inspection (DPI). It changes how connections start, right on your device. No remote server or root certificate is required.

<p align="center">
  <img src="docs/screenshots/dashboard.png" width="31%" alt="Running proxy">
  <img src="docs/screenshots/settings.png" width="31%" alt="Strategy and DNS settings">
  <img src="docs/screenshots/tester.png" width="31%" alt="Strategy Tester results">
</p>

## Before you install

You need iOS or iPadOS 16 or later and a way to install the IPA file. iosdpi works in Safari and other apps that use the Wi-Fi proxy. It doesn’t cover mobile data or hide your IP address.

## Connect in three steps

1. Open iosdpi, tap **Start** and wait for **Running**. Enable **Background keep-alive** before switching to Safari. It resets when you relaunch the app.
2. Go to **Settings → Wi-Fi → ⓘ → Configure Proxy → Manual**. Enter the values below and save.

   | Server | HTTP port | Authentication |
   | :--- | :--- | :--- |
   | `127.0.0.1` | `8080` | Off |

   Use the port shown in the app if you changed it.

3. Open a page in Safari. If it still won’t load, tap **Test** in iosdpi and compare presets. Start with **TLS + TCP Split**.

> [!IMPORTANT]
> **Before stopping iosdpi**
> Restore the previous Wi-Fi proxy setting, usually **Off**. Otherwise Safari may lose its connection.

**Need exceptions for local sites?** Choose [Automatic setup](docs/INSTALL.md#optional-automatic-setup) for PAC bypass rules. If the tester passes but Safari stalls, try Manual again.

## Explore

[Settings and presets](docs/SETTINGS.md) · [Privacy](docs/PRIVACY.md) · [Build and test](docs/BUILDING.md) · [Architecture](docs/ARCHITECTURE.md) · [Benchmarks](docs/BENCHMARKS.md) · [Report an issue](https://github.com/il1rian/iosdpi/issues)

## Similar projects

- [ByeDPI](https://github.com/hufrea/byedpi)
- [GoodbyeDPI](https://github.com/ValdikSS/GoodbyeDPI)
- [ByeByeDPI](https://github.com/romanvht/ByeByeDPI)

---

**Created by [@il1rian](https://github.com/il1rian)**

I built the iOS app and its C proxy engine from scratch. I didn’t reuse another project’s app or engine code.

[GPL-3.0-only](LICENSE) · [Attribution](NOTICE)
