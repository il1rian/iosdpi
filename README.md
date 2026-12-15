<div align="center">

![iosdpi](docs/iosdpi_banner.svg)

**A local Wi-Fi proxy for iPhone and iPad**

**English** · [Русский](docs/README.ru.md) · [Türkçe](docs/README.tr.md) · [简体中文](docs/README.zh-Hans.md)

[**↓ Get iosdpi**](https://github.com/il1rian/iosdpi/releases) &nbsp; · &nbsp; [Installation guide](docs/INSTALL.md) &nbsp; · &nbsp; [Troubleshooting](docs/TROUBLESHOOTING.md)

</div>

When a site won’t open on Wi-Fi, iosdpi changes how the connection starts. It runs on your device, so you don’t need to rent a server or install a certificate.

## Before you install

You need iOS or iPadOS 16 or later and a way to sign the IPA. iosdpi works in Safari and other apps that use the Wi-Fi proxy. It doesn’t cover mobile data or hide your IP address.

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

---

**Created by [@il1rian](https://github.com/il1rian)**

I built the iOS app and its C proxy engine from scratch. I didn’t reuse another project’s app or engine code.

[GPL-3.0-only](LICENSE) · [Attribution](NOTICE)

You can use, modify and sell copies under GPLv3. When sharing a covered derivative, keep the attribution, license it under GPLv3 and provide the matching source to recipients.
