# Get connected again

[Home](../README.md) · [Setup](INSTALL.md) · [Settings](SETTINGS.md)

**If you lost internet access**, go to **Settings → Wi-Fi → ⓘ → Configure Proxy**, restore your previous setting (usually **Off**) and save. Check that normal sites work again before restarting iosdpi.

## What do you see?

| Symptom | First thing to try |
| --- | --- |
| Safari says the connection was lost, but Strategy Tester passes | Switch **Automatic** to **Manual**. Use `127.0.0.1`, the HTTP port and no authentication. Keep the same preset for this comparison. |
| Everything stops after switching apps | Reopen iosdpi. Check **Running** and turn on **Background keep-alive**. Check it again after calls, interruptions or relaunches. |
| The engine won't start | Check for an occupied port. In Custom tuning choose three different ports from 1024 to 65535. Save, then update Wi-Fi if the HTTP or PAC port changed. |
| The connection counter stays flat | Check the connected Wi-Fi network, server and HTTP port. Try a fresh Safari tab. An existing connection can be reused without increasing the counter. |
| A local printer or intranet stops working | Restore your previous network settings. If you use Automatic, add a bypass suffix for the local domain. Manual ignores the PAC list. |
| One app fails, Safari works | The app may ignore Wi-Fi proxy settings or use a different transport. Cellular and UDP traffic are outside iosdpi's scope. |
| A site returns 403 or shows a challenge | The server sent an HTTP response. Changing presets may have no effect on the site's access policy. |
| A page shows a certificate warning | Stop. Check the address and test with the proxy disabled. iosdpi does not need you to trust a new root certificate. |

## Test one change at a time

1. Start with **TLS + TCP Split**. Compare a control URL such as `https://example.com` with the affected site in **Test**.
2. If both fail, check connectivity and the selected DNS provider. Try another resolver you trust. Changing DNS clears the proxy's cache.
3. If only one fails, compare presets and open the page again in Safari. A new preset affects new connections. Stop a test before returning to normal browsing.
4. The tester uses the local HTTP proxy directly. A passing HTTP status does not prove that all images, scripts or redirects will load in Safari.

## Report a reproducible problem

Open **? → Report an issue** or [GitHub Issues](https://github.com/il1rian/iosdpi/issues). Include the iosdpi version, iOS version, Wi-Fi proxy mode, preset, DNS provider, keep-alive state and what happened with Manual versus Automatic. Include a public test URL only if you are comfortable sharing it.

Verbose logs can show time spent on DNS, TCP and the first reply. For HTTPS that reply is usually the TLS handshake. It does not measure first paint. Review any excerpt before posting. Remove hostnames, private addresses, tokens, configuration links and unrelated browsing history. Never post signing credentials.
