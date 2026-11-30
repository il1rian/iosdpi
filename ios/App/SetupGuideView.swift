import SwiftUI
import UIKit

struct SetupGuideView: View {
    @ObservedObject var model: AppModel

    var body: some View {
        Form {
            Section {
                StepRow(number: 1, text: "Open Settings, tap Wi-Fi, then tap the blue (i) next to your network.")
                StepRow(number: 2, text: "Tap Configure Proxy, then Manual.")
                StepRow(number: 3, text: "Set Server to 127.0.0.1 and Port to \(model.httpPort).")
                StepRow(number: 4, text: "Or choose Automatic and enter the PAC URL below.")
                StepRow(number: 5, text: "Return to ByeDPI and tap Start. Keep the app in the foreground, or turn on Background keep-alive.")
                StepRow(number: 6, text: "Open https://example.com to verify, then run the in-app Strategy Tester.")
            } header: {
                Text("Wi-Fi proxy setup")
            } footer: {
                Text("The engine must be running before you enable the proxy. If the proxy is enabled while the engine is stopped, Safari will show a connection error.")
            }

            Section("Values to copy") {
                CopyRow(title: "Server", value: "127.0.0.1")
                CopyRow(title: "HTTP port", value: "\(model.httpPort)")
                CopyRow(title: "SOCKS5 port", value: "\(model.socksPort)")
                CopyRow(title: "PAC URL", value: model.pacURL)
            }

            Section {
                Link(destination: URL(string: "https://example.com")!) {
                    Label("Open https://example.com", systemImage: "safari")
                }
            } header: {
                Text("Verify")
            } footer: {
                Text("A successful load means HTTP/HTTPS traffic is flowing through the local proxy. Then use Strategy Tester to compare presets.")
            }

            Section {
                Text("PAC is best for Safari and system-wide traffic: the system asks the PAC listener which proxy to use. SOCKS5 is for apps that support a SOCKS proxy directly, usually through a local client that can point at 127.0.0.1:\(model.socksPort).")
                    .font(.footnote)
            } header: {
                Text("SOCKS5 and PAC")
            }

            Section("Troubleshooting") {
                DisclosureGroup("Proxy is on but nothing loads") {
                    Text("Check that the status dot on the main screen is green and the engine is running. Confirm the proxy port matches the HTTP port shown above. If the app was suspended in the background, enable Background keep-alive.")
                        .font(.footnote)
                }
                DisclosureGroup("Port already in use") {
                    Text("Another app, or a previous instance of ByeDPI, is holding the port. Stop it, then open Custom tuning, change the HTTP, SOCKS5 and PAC ports, and tap Save. Saving restarts the engine so the new listeners bind.")
                        .font(.footnote)
                }
                DisclosureGroup("Cellular traffic is not proxied") {
                    Text("The iOS Wi-Fi proxy setting only affects traffic on that Wi-Fi network. Cellular traffic bypasses it completely, and so does traffic on other Wi-Fi networks. Test while connected to the same Wi-Fi network.")
                        .font(.footnote)
                }
                DisclosureGroup("Some apps still fail") {
                    Text("Apps that pin certificates, use their own networking stack, or ignore the system proxy can still fail. This is expected: the bypass works at the TCP/TLS record layer, not by installing a trusted certificate. Safari and ordinary apps are the best test.")
                        .font(.footnote)
                }
                DisclosureGroup("The app stops when I switch apps") {
                    Text("iOS suspends background apps. Turn on Background keep-alive on the main screen. It plays a silent audio loop so the proxy keeps running; it mixes with your music and can be turned off.")
                        .font(.footnote)
                }
            }

            Section {
                Text("Free Apple ID builds expire after 7 days. Re-sign the same unsigned IPA with Sideloadly or AltStore to keep using it. A paid developer account is only needed for the optional Network Extension target, which is not part of the default app.")
                    .font(.footnote)
            } header: {
                Text("Sideloading")
            }
        }
        .navigationTitle("Setup Guide")
        .navigationBarTitleDisplayMode(.inline)
    }
}

private struct StepRow: View {
    let number: Int
    let text: String

    var body: some View {
        HStack(alignment: .top, spacing: 10) {
            Text("\(number)")
                .font(.caption.bold())
                .foregroundColor(.accentColor)
                .frame(width: 22, height: 22)
                .background(Circle().fill(Color.accentColor.opacity(0.15)))
            Text(text)
                .font(.subheadline)
                .fixedSize(horizontal: false, vertical: true)
        }
        .padding(.vertical, 2)
    }
}

private struct CopyRow: View {
    let title: String
    let value: String

    var body: some View {
        HStack {
            VStack(alignment: .leading, spacing: 2) {
                Text(title)
                    .font(.caption)
                    .foregroundColor(.secondary)
                Text(value)
                    .font(.system(.body, design: .monospaced))
                    .lineLimit(1)
                    .minimumScaleFactor(0.7)
            }
            Spacer()
            CopyButton(value: value, label: title)
        }
    }
}

private struct CopyButton: View {
    let value: String
    let label: String
    @State private var copied = false

    var body: some View {
        Button {
            UIPasteboard.general.string = value
            copied = true
            DispatchQueue.main.asyncAfter(deadline: .now() + 1.5) {
                copied = false
            }
        } label: {
            Image(systemName: copied ? "checkmark.circle.fill" : "doc.on.doc")
                .foregroundColor(copied ? .green : .accentColor)
        }
        .buttonStyle(.borderless)
        .accessibilityLabel("Copy \(label)")
    }
}
