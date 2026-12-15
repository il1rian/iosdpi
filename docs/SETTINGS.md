# Choose a strategy

[Home](../README.md) · [Setup](INSTALL.md) · [Connection problems](TROUBLESHOOTING.md)

Start with **TLS + TCP Split** and your current DNS settings. If your site loads, leave them alone. The best choice can vary across networks and sites.

## Compare presets

| Preset | When to try it |
| --- | --- |
| None | Check how the local proxy behaves without changing the opening data. The connection still goes through iosdpi. |
| TLS Record Split | Try a smaller change to the opening TLS message. |
| TLS + TCP Split | Default on launch. Splits TLS records and sends the opening bytes in several writes. |
| TTL Disorder + Fast Retransmit | An alternative that depends on the network path. It may time out. |
| Aggressive | Try when simpler presets fail. It combines several methods and may add delay. |
| Custom | Edit an existing preset and save a configuration you can share. |

Tap **Test** with the engine running. Use one site that normally works and one you want to troubleshoot. Region lists replace your saved URLs and can include adult sites. Review the URLs before running the test.

Tests run sequentially. They change the live strategy during the run, so pause other browsing. A normal completion restores your original configuration. A pass means the request received a status from 200 through 399. The tester doesn't load the page's images or scripts.

## DNS

System Default uses the device resolver. The built-in encrypted choices are Cloudflare, Google, Quad9 and AdGuard. A custom server can be an HTTPS DNS endpoint or a UDP server address with an optional port. Choose a provider you trust.

Changing DNS clears the proxy cache. A failing custom resolver can prevent all proxied sites from opening. The proxy does not silently retry a failed lookup with a different provider.

## What survives a restart?

| Saved on the device | Resets when the app launches |
| --- | --- |
| Listener ports, DNS selection, custom DNS endpoint and test URLs | Preset, custom tuning, bypass list and background keep-alive |

The Wi-Fi proxy setting belongs to iOS and stays in place until you change it. If you change the HTTP port, update Manual in Settings too.

## Custom tuning

Select a starting preset first. Custom inherits its record split, TCP split and TTL options. The feature indicators show which controls apply. **Save** restarts a running engine and interrupts existing connections. Ports must be distinct and between 1024 and 65535.

Use **Copy Share Link** or **Copy JSON** to save settings. To restore, paste into **Import Config**, validate, review the preview and apply. The exported data includes DNS and PAC bypass settings. Share only after checking it for private values.
