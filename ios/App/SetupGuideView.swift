import SwiftUI

struct SetupGuideView: View {
    @ObservedObject var model: AppModel
    var isPresentedAsSheet = false

    @Environment(\.dismiss) private var dismiss
    @State private var copiedTitle: String?

    var body: some View {
        Form {
            Section {
                StepRow(number: 1, text: String(localized: "Start the engine in iosdpi (tap Start) and leave it running."))
                StepRow(number: 2, text: String(localized: "Open Settings, tap Wi-Fi, then tap the blue (i) next to your network."))
                StepRow(number: 3, text: String(localized: "Tap Configure Proxy → Manual. Enter the server and HTTP port below, leave Authentication off, then tap Save."))
                StepRow(number: 4, text: String(localized: "Keep iosdpi in the foreground, or turn on Background keep-alive."))
                StepRow(number: 5, text: String(localized: "Open https://example.com to verify, then run the in-app Strategy Tester."))
            } header: {
                Text("Wi-Fi proxy setup")
            } footer: {
                Text("Manual skips PAC bypass rules. Before stopping iosdpi, set Configure Proxy to Off to keep browsing.")
            }

            Section("Manual proxy") {
                CopyableValueRow(title: String(localized: "Server"), value: "127.0.0.1", copiedTitle: $copiedTitle)
                CopyableValueRow(title: String(localized: "HTTP port"), value: "\(model.httpPort)", copiedTitle: $copiedTitle)
            }

            Section {
                CopyableValueRow(title: String(localized: "PAC URL"), value: model.pacURL, copiedTitle: $copiedTitle)
            } header: {
                Text("Automatic proxy (optional)")
            } footer: {
                Text("For PAC bypass rules, choose Automatic and paste this URL.")
            }

            Section {
                CopyableValueRow(title: String(localized: "SOCKS5 port"), value: "\(model.socksPort)", copiedTitle: $copiedTitle)
            }

            Section {
                Link(destination: URL(string: "https://example.com")!) {
                    Label("Open https://example.com", systemImage: "safari")
                }
            } header: {
                Text("Verify")
            } footer: {
                Text("If Strategy Tester passes but Safari stalls on Automatic, try Manual with the same preset.")
            }

            Section("Troubleshooting") {
                DisclosureGroup("Port already in use") {
                    Text("Another app, or a previous instance of iosdpi, is holding the port. Stop it, then open Custom tuning, change the HTTP, SOCKS5 and PAC ports, and tap Save. Saving restarts the engine so the new listeners bind.")
                        .font(.footnote)
                        .foregroundStyle(.secondary)
                }
                DisclosureGroup("Some apps still fail") {
                    Text("Apps that pin certificates, use their own networking stack, or ignore the system proxy can still fail. This is expected: the bypass works at the TCP/TLS record layer, not by installing a trusted certificate. Safari and ordinary apps are the best test.")
                        .font(.footnote)
                        .foregroundStyle(.secondary)
                }
                DisclosureGroup("The app stops when I switch apps") {
                    Text("iOS suspends background apps. Turn on Background keep-alive on the main screen. It plays a silent audio loop so the proxy keeps running; it mixes with your music and can be turned off.")
                        .font(.footnote)
                        .foregroundStyle(.secondary)
                }
            }
        }
        .navigationTitle("Setup Guide")
        .navigationBarTitleDisplayMode(.inline)
        .toolbar {
            if isPresentedAsSheet {
                ToolbarItem(placement: .confirmationAction) {
                    Button("Done") {
                        dismiss()
                    }
                }
            }
        }
    }
}

private struct StepRow: View {
    let number: Int
    let text: String

    var body: some View {
        HStack(alignment: .top, spacing: 10) {
            Text("\(number)")
                .font(.caption.bold())
                .monospacedDigit()
                .foregroundStyle(Color.accentColor)
                .frame(width: 22, height: 22)
                .background(Circle().fill(Color.accentColor.opacity(0.15)))
            Text(text)
                .font(.subheadline)
                .foregroundStyle(.primary)
                .fixedSize(horizontal: false, vertical: true)
        }
        .padding(.vertical, 2)
    }
}
