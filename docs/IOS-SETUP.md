# ByeDPI on iOS — Windows sideloading guide

This app is a SwiftUI front end for the local ByeDPI-style proxy in `core/`.
It binds HTTP, SOCKS5 and PAC listeners to `127.0.0.1`; it has no entitlements
and does not use NetworkExtension, so a free Apple ID can sign it.

Requirements: Windows 11, an iPhone running iOS 16 or newer, a USB cable, and
a free Apple ID. No Mac is needed to install the prebuilt unsigned IPA.

## 1. Build the IPA with GitHub Actions

1. Create an empty repository on GitHub, then from the project root:

   ```bash
   git init
   git add .
   git commit -m "ByeDPI iOS"
   git branch -M main
   git remote add origin <YOUR-REPO-URL>
   git push -u origin main
   ```

2. Open the repository on GitHub and click **Actions**.
3. Select **ios-build** and wait for the run to finish. The workflow first runs
   the C test suite on macOS, then builds the unsigned app with XcodeGen and
   `xcodebuild`.
4. Open the completed run and download the **ByeDPI-iOS-unsigned-ipa** artifact.
5. Extract the downloaded zip. It contains `ByeDPI-iOS-unsigned.ipa` and a
   `.sha256` checksum file.

The IPA is unsigned. That is intentional: Sideloadly, AltStore and SideStore
sign it with your own Apple ID during installation.

## 2. Install with Sideloadly

1. Install **Sideloadly** from its official site.
2. Install **iTunes** (or the **Apple Devices** app) from the Microsoft Store so
   Windows has the Apple mobile device drivers.
3. Connect the iPhone 17 by USB, unlock it, and tap **Trust** on the phone.
4. Open Sideloadly. Select your iPhone in the **iDevice** list.
5. Drag `ByeDPI-iOS-unsigned.ipa` onto the IPA field, or click the IPA icon and
   choose the file.
6. Enter your Apple ID in the **Apple account** field and click **Start**.
7. Enter the Apple ID password and complete two-factor authentication if asked.
8. On the iPhone, open **Settings > General > VPN & Device Management**, tap
   your Apple ID under **Developer App**, then tap **Trust "..."**.
9. Launch **ByeDPI** from the Home Screen.

## 3. Install with AltStore or SideStore

1. Install **AltServer** on Windows from the official AltStore site, and install
   iTunes and iCloud from Apple (the Microsoft Store versions also work).
2. Connect the iPhone by USB, or keep it on the same Wi-Fi network.
3. In AltServer's tray menu, choose **Install AltStore** and select the iPhone.
   Enter your Apple ID when prompted.
4. On the iPhone, open **AltStore**, go to **My Apps**, tap **+**, and select
   `ByeDPI-iOS-unsigned.ipa` (transfer it to the phone first, for example with
   the Files app or iCloud Drive).
5. SideStore uses the same idea: install SideStore with AltServer or its
   pairing-file flow, then use **My Apps > +** and pick the IPA.

Free Apple ID signatures expire after **7 days**. Re-sign from AltStore's
**My Apps** tab, or run Sideloadly again, to keep using the app. AltStore can
refresh automatically when the phone and AltServer are on the same network.

## 4. First run in the app

1. Open **ByeDPI** and tap **Start**. The status dot turns green.
2. Tap **Setup Guide** in the app and follow the Wi-Fi steps:
   **Settings > Wi-Fi > (i) > Configure Proxy > Manual**, Server
   `127.0.0.1`, Port equal to the HTTP port shown in the app.
   For PAC, choose **Automatic** and use
   `http://127.0.0.1:<PAC port>/proxy.pac`.
3. Return to ByeDPI. Keep it in the foreground, or turn on
   **Background keep-alive** (a silent audio loop; it mixes with your music).
4. Open `https://example.com` in Safari to confirm traffic flows.
5. In ByeDPI, open **Strategy Tester**, keep the default URL, select presets,
   and tap **Run tests**. The original preset is restored when the run ends.

## 5. Troubleshooting

**"Unable to install" in Sideloadly or AltStore**
A free Apple ID can register only a limited number of App IDs per week and can
have only three sideloaded apps at a time. Delete an unused sideloaded app,
wait for the weekly limit to reset, or use a different Apple ID.

**"Untrusted Developer" when opening the app**
Go to **Settings > General > VPN & Device Management > Developer App**, tap your
Apple ID, and tap **Trust "..."**. Then launch the app again.

**The proxy stops when the app is in the background**
iOS suspends background apps. Turn on **Background keep-alive** on the main
screen. It plays silence through the audio session so the proxy keeps running.
This is a sideloading convenience, not an App Store feature; switch it off when
you do not need it.

**"Port already in use" or the engine will not start**
Another app or an older ByeDPI instance is holding 8080, 1080 or 8081. Stop the
other app, open **Custom tuning**, change the HTTP, SOCKS5 and PAC ports, and
tap **Save**. Saving restarts the engine so the new listeners bind. All three
ports must be different.

**Safari loads nothing while the proxy is on**
Confirm the engine is running (green dot), the proxy port matches the HTTP port,
and the phone is on the same Wi-Fi network. Cellular traffic is not covered by
the Wi-Fi proxy setting. Some apps pin certificates or ignore the system proxy
and will still fail; that is expected.

**The app expired after a week**
Free Apple ID builds expire after 7 days. Re-sign the same IPA with Sideloadly
or AltStore. A paid developer account is only required for the optional Network
Extension target, which is commented out in `ios/project.yml` and is not part
of the default app.
