# Install and update iosdpi

[Home](../README.md) · [Troubleshooting](TROUBLESHOOTING.md) · [Privacy](PRIVACY.md)

You need an iPhone or iPad running **iOS or iPadOS 16 or later**, a Wi-Fi network, and a way to sign and install an IPA. An IPA is an iOS app package. The download is unsigned. Opening it in Files won't install it.

## Get the app

1. Visit [official releases](https://github.com/il1rian/iosdpi/releases). Choose a release and expand **Assets**. Look for `iosdpi-unsigned.ipa`. The source archives are for building the app yourself.
2. Check that the owner is **il1rian**. Avoid repackaged copies and third-party signing websites asking for credentials. If you want to verify the file, compare its SHA-256 with the release checksum **before** signing.
3. Use your usual sideloading tool to sign and install the IPA. If you're new to this, start with the official instructions for [AltStore Classic](https://faq.altstore.io/) or [Sideloadly](https://sideloadly.io/). A free Apple ID can be used for development signing. Follow the tool's instructions for renewal.
4. Open iosdpi and tap **Start**. Wait until the status says **Running** before changing Wi-Fi settings. You don't need to install a root certificate or a VPN profile for iosdpi.

<details>
<summary>Verify a download on a computer</summary>

In the folder with the IPA, run the appropriate command and compare the complete hash to the one from the official release.

| System | Command |
| --- | --- |
| Windows PowerShell | `Get-FileHash .\iosdpi-unsigned.ipa -Algorithm SHA256` |
| macOS | `shasum -a 256 iosdpi-unsigned.ipa` |
| Linux | `sha256sum iosdpi-unsigned.ipa` |

A mismatch means you should stop and check the file and version. Signing changes the hash.

</details>

## Connect Safari

Enable **Background keep-alive** if you want the proxy running while you use another app. Check that it's active. This optional feature uses a silent audio session, and iOS can still suspend the app.

In **Settings → Wi-Fi**, tap **ⓘ** beside the connected network. Open **Configure Proxy → Manual**.

| Field | Enter |
| --- | --- |
| Server | `127.0.0.1` |
| Port | The **HTTP port** in iosdpi, normally `8080` |
| Authentication | Off |

Tap **Save**. Open a new tab in Safari, visit a site and check that the connection counter in iosdpi increases. Test the site you actually want to use. A working control page alone doesn't establish that your chosen site works.

This setting applies to one Wi-Fi network. Leave managed networks alone unless you have permission to change their configuration. Record any existing proxy setting so you can restore it.

## Stop or update safely

**Restore the previous Wi-Fi proxy setting before stopping the engine.** If you had no proxy, choose **Off** and save. Do this before uninstalling, updating or letting your signing profile expire.

To update, install the new IPA through the same signing tool, then launch iosdpi and start it again. Verify the HTTP port before restoring Manual. Ports, DNS preferences and tester URLs persist across normal launches. The preset, custom tuning, bypass list and keep-alive reset. Export a custom configuration you want to keep.

## Optional Automatic setup

Use this if you need rules for sites that should skip the proxy. Choose **Automatic** and paste the PAC URL from iosdpi, normally `http://127.0.0.1:8081/proxy.pac`. PAC is a small script that chooses a route for each host.

Plain hostnames, `*.local`, loopback and literal IPv4 addresses in 10/8 and 192.168/16 go direct. Add private domain suffixes under **Custom tuning** before browsing if you don't want them sent to your selected resolver. Other requests can fall back to a direct connection if the proxy is unavailable.

If the tester passes but Safari stalls or loses the connection, try **Manual**. Manual skips the script, including all its bypass rules and its direct fallback.
