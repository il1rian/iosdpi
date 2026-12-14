<div align="center">

![iosdpi](docs/iosdpi_banner.svg)

**iOS DPI-circumvention proxy**

<p align="center">
  <a href="https://developer.apple.com/ios/"><img src="https://img.shields.io/badge/iOS-16%2B-0080FF?style=for-the-badge&logo=apple&logoColor=white" alt="iOS 16+"></a>
  <a href="https://www.swift.org/"><img src="https://img.shields.io/badge/Swift-5.9-F05138?style=for-the-badge&logo=swift&logoColor=white" alt="Swift 5.9"></a>
  <a href="https://en.wikipedia.org/wiki/C11_(C_standard_revision)"><img src="https://img.shields.io/badge/C11-555555?style=for-the-badge&logo=c&logoColor=white" alt="C11"></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/License-Apache%202.0-0047B3?style=for-the-badge&logo=apache&logoColor=white" alt="License: Apache 2.0"></a>
</p>

**Other language versions:** **English** · [Русский](docs/README.ru.md) · [简体中文](docs/README.zh-Hans.md) · [Türkçe](docs/README.tr.md)

</div>

A loopback DPI-circumvention proxy for iPhone/iPad. The app runs a small
local proxy engine on your device and desynchronizes the first bytes of each
connection (TLS ClientHello record splitting, TCP segmentation, low-TTL
decoys, HTTP `Host:` obfuscation) so that deep-packet-inspection middleboxes
that key on the initial packet/ClientHello don't recognize — and therefore
don't block/reset — the flow. Ordinary apps keep using their normal TLS;
nothing is decrypted and no certificate is installed.

Deep internals live in [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md);
contributor/agent invariants in [`AGENTS.md`](AGENTS.md).

## How it works (high level)

1. You tap **Start** in the app. The built-in C engine binds three listener
   sockets on `127.0.0.1`: HTTP proxy (default `8080`), SOCKS5 (default
   `10808`), and a PAC server (default `8081`).
2. You point Wi-Fi at the PAC URL (below). Apps that honor the iOS system
   proxy now send their connections through `127.0.0.1:<HTTP port>`.
3. For each connection the engine resolves the hostname (system DNS, a
   custom UDP DNS server, or DNS-over-HTTPS), opens its own TCP connection
   to the destination, waits briefly for the client's first payload, applies
   the active strategy to just that first payload, then relays the rest of
   the stream untouched in both directions.

Because it depends on the iOS per-network proxy setting, it only affects the
Wi-Fi network you configure and only apps that respect the system proxy.
Cellular traffic is not proxied.

## Requirements & Building

Verified from the project configuration (`ios/project.yml`, CI workflow):

- **iOS 16.0+** deployment target; iPhone and iPad; Swift 5.9 language mode;
  C11 engine compiled directly into the app target.
- **Xcode + XcodeGen on macOS** to build locally (the `.xcodeproj` is
  generated, not checked in). CI builds with Xcode 27; no exact local Xcode
  version is pinned by the repo.
- **No paid developer account or entitlements are required.** The app target
  is deliberately configured unsigned (`CODE_SIGNING_ALLOWED=NO`) so it can
  be sideloaded with a free Apple ID (e.g. Sideloadly / AltStore / SideStore);
  those tools re-sign the IPA on your machine. There is no VPN/Network
  Extension, no App Group, and no background mode beyond `audio` (used only
  by the optional keep-alive).

Build the app:

```sh
cd ios
brew install xcodegen
xcodegen generate        # creates ios/iosdpi.xcodeproj (gitignored)
# Open iosdpi.xcodeproj in Xcode, select scheme "iosdpi", and run to your device.
```

Unsigned release build (what CI does):

```sh
xcodebuild -project iosdpi.xcodeproj -scheme iosdpi -sdk iphoneos \
  -configuration Release -derivedDataPath build \
  CODE_SIGNING_ALLOWED=NO CODE_SIGN_IDENTITY="" CODE_SIGNING_REQUIRED=NO build
```

Bundle ID is `com.iosdpi.app` (`PRODUCT_BUNDLE_IDENTIFIER`); change it in
`ios/project.yml` before generating if you need your own for sideloading.

Build/test the C core without Xcode (Linux or macOS with `clang`, `make`,
and `python3`):

```sh
make -C core test     # full C test suite (release, -Werror)
make -C core asan     # same suite under ASan+UBSan
```

The optional Linux [page benchmark](docs/ARCHITECTURE.md#linux-page-benchmark) uses curl and Playwright
Chromium to visit all 12 Turkey URLs, including adult sites.

The iOS app itself requires macOS with Xcode/XcodeGen, or GitHub Actions.

## Usage on iOS

1. **Start the engine in the app.** Open iosdpi and tap **Start** in the
   floating bottom bar. Wait for the status to show **Running**. (The ports
   and PAC URL shown on the main screen — defaults HTTP `8080`, SOCKS5
   `10808`, PAC `8081` — are the values to use below; copy the PAC URL from
   the app.)
2. **Configure the Wi-Fi proxy.** Open **Settings → Wi-Fi**, tap the blue
   **(i)** next to your network, then **Configure Proxy → Automatic**, and
   paste the PAC URL from step 1 (default: `http://127.0.0.1:8081/proxy.pac`).
   Turn the proxy setting on (**Done/Save** on iOS versions that show it).
   - The engine must be running while you browse with the proxy enabled; if
     it is stopped, proxy-honoring apps will fail to connect (the PAC script
     falls back to `DIRECT`, but a direct connection is exactly what DPI may
     block). Start the engine first, then enable the proxy.
   - The same PAC URL must be re-entered for each Wi-Fi network you use.
3. **Verify.** Open `https://example.com` in Safari. If it loads, traffic is
   flowing. Then use the in-app **Strategy Tester** (bottom bar **Test**) to
   compare presets against your URLs — it can load preset Turkey / Russia /
   China URL lists (2 control sites + 10 widely blocked sites each).
4. **Stop / undo.** Tap **Stop** in the app, and/or set Configure Proxy back
   to **Off** in Settings. Repeat step 2 per network.

The PAC script skips DNS lookups. It sends literal 10.x.x.x and 192.168.x.x
addresses directly. For internal names such as `printer.office.example`,
add the suffix to PAC bypass before browsing to keep queries off external
DNS. Plain names and `*.local` already go direct. To refresh an old PAC
after updating, save the URL with `?v=2` appended.

Optional app features, in the order they appear on the main screen:

- **Strategy**: five presets (`None`, `TLS Record Split`, `TLS + TCP Split`,
  `TTL Disorder + Fast Retransmit`, `Aggressive`). The app launches with
  `TLS + TCP Split`. Switching presets applies immediately to new
  connections.
- **Custom tuning**: fine-grained knobs (TTL value/delay, chunk delay,
  TCP-split count, TLS record count, split offset — `0` = auto/SNI midpoint,
  initial-wait, padding target, Host-mix toggles, MSG_OOB, verbose logging,
  listener ports, PAC bypass suffix list). Saving marks the preset Custom
  and restarts the engine so port changes bind. Custom tuning can be shared:
  **Copy Share Link / Copy JSON** under "Share configuration", and
  **Import Config…** on another device (paste → Validate → Apply).
- **DNS**: System Default, or DoH presets for Cloudflare
  (`https://1.1.1.1/dns-query`), Google (`https://8.8.8.8/dns-query`),
  Quad9 (`https://9.9.9.9/dns-query`), AdGuard
  (`https://94.140.14.14/dns-query`), or a Custom endpoint (DoH `https://…`
  URL or UDP `IP[:port]` / `[IPv6][:port]`). Switching flushes the DNS cache
  immediately. Ports must be 1024–65535 and all different.
- **Background keep-alive** (off by default): plays a silent audio loop so
  iOS is less likely to suspend the proxy while you use other apps. It mixes
  with your music (does not duck it) and can be toggled off any time.
  Without it, iOS may suspend the app in the background and connections will
  stall until you return.
- **Live stats / Live log**: connection/byte/desync counters and the engine
  log (verbose mode adds TRACE/DEBUG, including opening timings through the first server bytes). The toolbar share button copies a
  diagnostics bundle (status, stats, last 50 log lines).

## Architecture summary

- `core/` — portable C11 engine: one event-loop thread (kqueue on Apple
  platforms, `poll` elsewhere) serving HTTP-proxy, SOCKS5, and PAC listeners;
  async DNS (system/UDP/DoH) on worker threads; per-connection tunnel that
  buffers the first payload, applies Stage A rewrites (TLS record split,
  RFC 7685 padding, HTTP Host mix) and Stage B segmentation (TCP split,
  low-TTL decoy + fast-retransmit tail, optional `MSG_OOB`), then relays.
- `ios/` — SwiftUI app (single target/scheme `iosdpi`): `AppModel` state,
  `CoreBridge` as the only Swift→C facade (lifecycle, log ring, DoH via
  `URLSession`), preset/custom UI, strategy tester, config sharing, silent
  audio keep-alive. Localized via `Localizable.xcstrings` (English source;
  Russian, Simplified Chinese, and Turkish translations). No
  NetworkExtension/VPN code exists.
- Tests: 8 C suites via `make -C core test|asan`, plus
  standalone Swift config tests and static iOS validation in CI/QA scripts.

See [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) for the full lifecycle,
packet-level details, and observed limitations; [`AGENTS.md`](AGENTS.md) for
the contributor contract.

## Known limitations / notes

Factual scope of the current implementation:

- **Wi-Fi + proxy-honoring apps only.** Cellular traffic never uses the PAC.
  Apps with their own networking stack, certificate pinning, or that ignore
  the system proxy bypass iosdpi entirely (expected; Safari and ordinary
  apps are the representative test).
- **No decryption/MITM.** The engine forwards TCP byte streams; it never
  terminates TLS. Strategies act on the opening bytes of a TCP connection
  (ClientHello / first HTTP request), so they only help against DPI that
  keys on those initial bytes.
- **TCP only.** HTTP proxy (CONNECT and `http://` absolute-URI; origin-form
  requests to the HTTP listener are rejected), SOCKS5 CONNECT (no-auth;
  no UDP/BIND), and PAC over loopback HTTP. No QUIC/UDP forwarding.
- **iOS background limits.** Without the audio keep-alive, iOS suspends the
  app in the background and proxied connections stall. The keep-alive is a
  sideload-oriented workaround, not an App Store mechanism.
- **Bounded ClientHello reassembly.** The proxy can combine multiple TLS
  records when the first contains the handshake header. Oversized or
  incomplete hellos may pass through without SNI-aware splitting.
- **Port/loopback constraints.** Listeners bind `127.0.0.1` in the app
  (ports 1024–65535, distinct); the PAC file always returns
  `PROXY 127.0.0.1:<HTTP port>; DIRECT`. Settings made in Custom tuning
  (tuning values, PAC bypass, keep-alive) do not persist across app launches
  — only ports, DNS choice, and tester URLs do.
- **Unsigned/sideloaded build.** CI produces an unsigned IPA intended for
  re-signing by sideloading tools; there is no App Store build in this repo.

## License

Licensed under the Apache License, Version 2.0 — see [`LICENSE`](LICENSE).
