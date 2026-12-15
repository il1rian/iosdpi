# What leaves your device?

[Home](../README.md) · [Setup](INSTALL.md) · [Settings](SETTINGS.md)

iosdpi runs a proxy on your iPhone or iPad. It opens connections to the destination itself. There is no iosdpi relay account or analytics service. **Websites still see your network's public IP address.** This app does not provide anonymity.

| When you… | What happens |
| --- | --- |
| Browse an HTTPS site | The proxy sees the requested host and port and can inspect the opening TLS handshake. It does not install a certificate or decrypt page contents. Your network can still observe connection metadata. |
| Browse plain HTTP | The traffic is unencrypted. The proxy reads request headers and can rewrite the request. |
| Select DNS | The operating system or chosen resolver receives lookups. DNS over HTTPS encrypts the query on the way to the provider. The provider still sees it. Other apps and the OS can make their own queries. |
| Run Strategy Tester | Your device contacts each selected URL for each selected preset. Sites and resolvers may record those requests. Region lists include adult sites. Review the list before starting. |
| Open a project link | Your browser contacts GitHub. No logs are attached automatically. |

## Local data and sharing

- Ports, DNS settings including a custom endpoint, and tester URLs are saved in app preferences. Avoid placing secrets in URLs.
- The live log keeps up to 500 entries in memory. Verbose entries can reveal hostnames, addresses, timing and errors. Clearing the log does not erase copies you already shared.
- Configuration links contain encoded JSON. Anyone with a link can read its settings, including custom DNS and bypass domains. Inspect imports before applying them.
- The listeners bind to loopback and have no proxy password. Other software on the same device may be able to connect. Keep the engine off when you do not need it.

## Which connections are covered?

Only apps that honor the configured Wi-Fi proxy use it. Mobile data, UDP and direct connections are outside its scope. Automatic mode can bypass a host or fall back to direct access. Manual skips PAC rules. Neither mode guarantees access or prevents other connections.
