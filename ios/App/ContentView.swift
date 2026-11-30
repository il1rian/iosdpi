import SwiftUI
import UIKit

struct ContentView: View {
    @ObservedObject var model: AppModel

    @State private var showingCustomTuning = false
    @State private var showingSetupGuide = false
    @State private var logsExpanded = false
    @State private var copiedLabel: String?

    var body: some View {
        NavigationStack {
            ZStack {
                // Clean native background - no ambient backdrop, no glass
                Color(.systemGroupedBackground)
                    .ignoresSafeArea()

                VStack(spacing: 0) {
                    // Main scrollable content - clean native Form
                    Form {
                        headerSection
                        setupGuideLinkSection
                        portsSection
                        strategySection
                        statsSection
                        keepAliveSection
                        toolsSection
                        logSection
                    }
                    .scrollContentBackground(.hidden) // Let native background show
                    .background(Color(.systemGroupedBackground))
                }
            }
            .navigationTitle("iosdpi")
            .sheet(isPresented: $showingCustomTuning) {
                CustomTuningView(model: model)
            }
            .sheet(isPresented: $showingSetupGuide) {
                SetupGuideView(model: model)
            }
            // Floating bottom control bar with native Liquid Glass
            .safeAreaInset(edge: .bottom) {
                FloatingControlBar(
                    isRunning: model.isRunning,
                    onStart: { model.start() },
                    onStop: { model.stop() },
                    onStrategyTest: { model.runStrategyTests(urls: ["https://example.com"], presets: [.tlsRecordSplit, .ttlDisorderFast, .tlsTcpSplit, .aggressive]) },
                    onSetupGuide: { showingSetupGuide = true },
                    isTransitioning: model.isTransitioning
                )
            }
        }
    }

    private var headerSection: some View {
        Section {
            HStack(spacing: 12) {
                Circle()
                    .fill(model.isRunning ? Color.green : Color.gray)
                    .frame(width: 10, height: 10)
                VStack(alignment: .leading, spacing: 2) {
                    Text("iosdpi")
                        .font(.title2.bold())
                    Text("\(model.versionText) · \(model.statusText)")
                        .font(.footnote)
                        .foregroundColor(.secondary)
                }
                Spacer()
            }
            .padding(.vertical, 2)
        }
        // No cleanCard on header - keep header clean
    }

    private var setupGuideLinkSection: some View {
        Section {
            NavigationLink {
                SetupGuideView(model: model)
            } label: {
                Label("Setup Guide", systemImage: "wifi")
            }
        }
        // No cleanCard on link section - keep clean
    }

    // Control section removed - now in floating bottom bar

    private var portsSection: some View {
        Section {
            PortRow(title: "HTTP proxy", value: "\(model.httpPort)", copied: $copiedLabel)
            PortRow(title: "SOCKS5", value: "\(model.socksPort)", copied: $copiedLabel)
            PortRow(title: "PAC", value: "\(model.pacPort)", copied: $copiedLabel)
        } header: {
            Text("Ports")
        } footer: {
            Text("All listeners bind to 127.0.0.1 only.")
        }
        .cleanCard(cornerRadius: 16)
    }

    private var strategySection: some View {
        Section {
            // Preset selector with native chip styling
            VStack(spacing: 8) {
                ForEach(Preset.allCases) { preset in
                    Button {
                        model.applyPreset(preset)
                    } label: {
                        HStack {
                            Text(preset.displayName)
                                .font(.subheadline.weight(.medium))
                                .foregroundStyle(model.selectedPreset == preset ? .white : .primary)
                            Spacer()
                            if model.selectedPreset == preset {
                                Image(systemName: "checkmark.circle.fill")
                                    .foregroundColor(.white)
                            }
                        }
                        .padding(.horizontal, 14)
                        .padding(.vertical, 10)
                        .frame(maxWidth: .infinity, alignment: .leading)
                    }
                    .buttonStyle(.plain)
                    .nativeChip(selected: model.selectedPreset == preset)
                }
            }
            .padding(.vertical, 4)

            Button {
                showingCustomTuning = true
            } label: {
                HStack {
                    Text("Custom tuning")
                    Spacer()
                    Image(systemName: "slider.horizontal.3")
                        .foregroundColor(.secondary)
                }
                .padding(.horizontal, 16)
                .padding(.vertical, 12)
            }
            .cleanCard(cornerRadius: 14)
        } header: {
            Text("Strategy")
        } footer: {
            Text("Preset changes are applied to the running engine immediately. Saving custom tuning restarts it so listener ports can change.")
        }
        // No cleanCard on strategy section header/footer - keep clean
    }

    private var statsSection: some View {
        Section("Live stats") {
            LazyVGrid(
                columns: [
                    GridItem(.flexible(), alignment: .leading),
                    GridItem(.flexible(), alignment: .leading)
                ],
                alignment: .leading,
                spacing: 10
            ) {
                StatCell(title: "Connections", value: "\(model.stats.connections_total)")
                StatCell(title: "Active", value: "\(model.stats.connections_active)")
                StatCell(title: "Bytes up", value: Self.humanBytes(model.stats.bytes_up))
                StatCell(title: "Bytes down", value: Self.humanBytes(model.stats.bytes_down))
                StatCell(title: "Desync applied", value: "\(model.stats.desync_applied)")
                StatCell(title: "TLS SNI parsed", value: "\(model.stats.tls_sni_parsed)")
                StatCell(title: "Record splits", value: "\(model.stats.tls_rec_split_applied)")
                StatCell(title: "TCP splits", value: "\(model.stats.tcp_split_applied)")
                StatCell(title: "TTL disorders", value: "\(model.stats.ttl_disorder_applied)")
                StatCell(title: "DNS hits / misses", value: "\(model.stats.dns_cache_hits) / \(model.stats.dns_cache_misses)")
                StatCell(title: "Timeouts", value: "\(model.stats.timeouts)")
                StatCell(title: "Failed", value: "\(model.stats.connections_failed)")
            }
            .padding(.vertical, 4)
        }
        .cleanCard(cornerRadius: 16)
    }

    private var keepAliveSection: some View {
        Section {
            Toggle("Background keep-alive", isOn: $model.keepAliveEnabled)
            if model.keepAliveActive {
                Label("Silent audio keep-alive is active", systemImage: "waveform")
                    .font(.caption)
                    .foregroundColor(.green)
            }
            if let error = model.keepAliveError {
                Text(error)
                    .font(.caption)
                    .foregroundColor(.red)
            }
        } footer: {
            Text("Plays a silent audio loop so iOS keeps the proxy alive while you use another app. It mixes with your music and never ducks it. This is a sideloading convenience — App Store review would reject it — and it can be switched off at any time.")
        }
        .cleanCard(cornerRadius: 16)
    }

    private var toolsSection: some View {
        Section {
            NavigationLink {
                StrategyTesterView(model: model)
            } label: {
                Label("Strategy Tester", systemImage: "checkmark.seal")
            }
        }
        .cleanCard(cornerRadius: 16)
    }

    private var logSection: some View {
        Section {
            DisclosureGroup(isExpanded: $logsExpanded) {
                LogConsoleView(logs: model.logs) {
                    model.clearLogs()
                }
                .frame(height: 260)
                .padding(.vertical, 4)
            } label: {
                HStack {
                    Text("Live log")
                    Spacer()
                    Text("\(model.logs.count) lines")
                        .font(.caption)
                        .foregroundColor(.secondary)
                }
            }
        }
        .cleanCard(cornerRadius: 16)
    }

    private static func humanBytes(_ value: UInt64) -> String {
        ByteCountFormatter.string(fromByteCount: Int64(clamping: value), countStyle: .binary)
    }
}

private struct PortRow: View {
    let title: String
    let value: String
    @Binding var copied: String?

    var body: some View {
        HStack {
            VStack(alignment: .leading, spacing: 2) {
                Text(title)
                    .font(.caption)
                    .foregroundColor(.secondary)
                Text(value)
                    .font(.system(.body, design: .monospaced))
            }
            Spacer()
            Button {
                UIPasteboard.general.string = value
                copied = title
                DispatchQueue.main.asyncAfter(deadline: .now() + 1.5) {
                    if copied == title {
                        copied = nil
                    }
                }
            } label: {
                Image(systemName: copied == title ? "checkmark" : "doc.on.doc")
            }
            .buttonStyle(.borderless)
            .accessibilityLabel("Copy \(title)")
        }
    }
}

private struct StatCell: View {
    let title: String
    let value: String

    var body: some View {
        VStack(alignment: .leading, spacing: 2) {
            Text(value)
                .font(.system(.body, design: .monospaced))
                .lineLimit(1)
                .minimumScaleFactor(0.7)
            Text(title)
                .font(.caption2)
                .foregroundColor(.secondary)
        }
    }
}