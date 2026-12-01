import SwiftUI

struct ContentView: View {
    @ObservedObject var model: AppModel
    @Environment(\.dynamicTypeSize) private var dynamicTypeSize

    @State private var showingCustomTuning = false
    @State private var showingSetupGuide = false
    @State private var showingStrategyTester = false
    @State private var copiedTitle: String?

    var body: some View {
        NavigationStack {
            Form {
                headerSection
                setupGuideLinkSection
                portsSection
                strategySection
                statsSection
                keepAliveSection
                toolsSection
                LogSectionView(logStore: model.logStore) {
                    model.clearLogs()
                }
            }
            .navigationTitle("iosdpi")
            .sheet(isPresented: $showingCustomTuning) {
                CustomTuningView(model: model)
            }
            .sheet(isPresented: $showingSetupGuide) {
                NavigationStack {
                    SetupGuideView(model: model, isPresentedAsSheet: true)
                }
            }
            .sheet(isPresented: $showingStrategyTester) {
                NavigationStack {
                    StrategyTesterView(model: model, isPresentedAsSheet: true)
                }
            }
            .safeAreaInset(edge: .bottom) {
                FloatingControlBar(
                    isRunning: model.isRunning,
                    isTransitioning: model.isTransitioning,
                    onStart: { model.start() },
                    onStop: { model.stop() },
                    onStrategyTest: { showingStrategyTester = true },
                    onSetupGuide: { showingSetupGuide = true }
                )
            }
        }
    }

    private var headerSection: some View {
        Section {
            HStack(spacing: 12) {
                Circle()
                    .fill(statusColor)
                    .frame(width: 10, height: 10)
                    .accessibilityHidden(true)

                VStack(alignment: .leading, spacing: 2) {
                    Text(model.statusText)
                        .font(.headline)
                        .foregroundStyle(.primary)
                    Text("iosdpi \(model.versionText) · \(model.selectedPreset.displayName)")
                        .font(.footnote)
                        .foregroundStyle(.secondary)
                        .lineLimit(2)
                }

                Spacer(minLength: 8)

                Text(statusBadgeText)
                    .font(.caption.weight(.semibold))
                    .foregroundStyle(statusColor)
                    .padding(.horizontal, 9)
                    .padding(.vertical, 4)
                    .background(Capsule().fill(statusColor.opacity(0.14)))
            }
            .padding(.vertical, 2)
        }
    }

    private var statusColor: Color {
        if model.isTransitioning {
            return .orange
        }
        if model.isRunning {
            return .green
        }
        if model.statusText.localizedCaseInsensitiveContains("failed") {
            return .red
        }
        return .secondary
    }

    private var statusBadgeText: String {
        if model.isTransitioning {
            return "Working"
        }
        return model.isRunning ? "Active" : "Idle"
    }

    private var setupGuideLinkSection: some View {
        Section {
            NavigationLink {
                SetupGuideView(model: model)
            } label: {
                HStack(spacing: 12) {
                    Image(systemName: "wifi")
                        .foregroundStyle(Color.accentColor)
                    VStack(alignment: .leading, spacing: 2) {
                        Text("Setup Guide")
                            .font(.body)
                            .foregroundStyle(.primary)
                        Text("Wi-Fi proxy & PAC instructions")
                            .font(.caption)
                            .foregroundStyle(.secondary)
                    }
                }
                .padding(.vertical, 2)
            }
        }
    }

    private var portsSection: some View {
        Section {
            CopyableValueRow(title: "PAC URL", value: model.pacURL, copiedTitle: $copiedTitle)
            CopyableValueRow(title: "HTTP proxy", value: "\(model.httpPort)", copiedTitle: $copiedTitle)
            CopyableValueRow(title: "SOCKS5", value: "\(model.socksPort)", copiedTitle: $copiedTitle)
            CopyableValueRow(title: "PAC port", value: "\(model.pacPort)", copiedTitle: $copiedTitle)
        } header: {
            Text("Ports")
        } footer: {
            Text("All listeners bind to 127.0.0.1 only.")
        }
    }

    private var strategySection: some View {
        Section {
            ForEach(Preset.allCases) { preset in
                Button {
                    Haptics.selection()
                    model.applyPreset(preset)
                } label: {
                    HStack {
                        Text(preset.displayName)
                            .font(.subheadline.weight(.medium))
                            .foregroundStyle(.primary)
                        Spacer()
                        if model.selectedPreset == preset {
                            Image(systemName: "checkmark")
                                .font(.subheadline.weight(.semibold))
                                .foregroundStyle(.tint)
                        }
                    }
                    .contentShape(Rectangle())
                }
                .buttonStyle(.plain)
            }

            Button {
                showingCustomTuning = true
            } label: {
                HStack {
                    Text("Custom tuning")
                        .foregroundStyle(.primary)
                    Spacer()
                    if model.selectedPreset == .custom {
                        Text("Edited")
                            .font(.caption)
                            .foregroundStyle(.secondary)
                    }
                    Image(systemName: "slider.horizontal.3")
                        .foregroundStyle(.secondary)
                }
                .contentShape(Rectangle())
            }
            .buttonStyle(.plain)
        } header: {
            Text("Strategy")
        } footer: {
            Text("Preset changes are applied to the running engine immediately. Saving custom tuning restarts it so listener ports can change.")
        }
    }

    private var statsSection: some View {
        let columns = Array(
            repeating: GridItem(.flexible(), alignment: .leading),
            count: dynamicTypeSize.isAccessibilitySize ? 1 : 2
        )

        return Section("Live stats") {
            LazyVGrid(columns: columns, alignment: .leading, spacing: 10) {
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
    }

    private var keepAliveSection: some View {
        Section {
            Toggle("Background keep-alive", isOn: $model.keepAliveEnabled)
                .onChangeCompat(of: model.keepAliveEnabled) { _ in
                    Haptics.selection()
                }
            if model.keepAliveActive {
                Label("Silent audio keep-alive is active", systemImage: "waveform")
                    .font(.caption)
                    .foregroundStyle(.green)
            }
            if let error = model.keepAliveError {
                Label(error, systemImage: "exclamationmark.triangle.fill")
                    .font(.caption)
                    .foregroundStyle(.red)
            }
        } footer: {
            Text("Plays a silent audio loop so iOS keeps the proxy alive while you use another app. It mixes with your music and never ducks it. This is a sideloading convenience — App Store review would reject it — and it can be switched off at any time.")
        }
    }

    private var toolsSection: some View {
        Section {
            NavigationLink {
                StrategyTesterView(model: model)
            } label: {
                Label("Strategy Tester", systemImage: "checkmark.seal")
            }
        }
    }

    private static let byteFormatter: ByteCountFormatter = {
        let formatter = ByteCountFormatter()
        formatter.countStyle = .binary
        return formatter
    }()

    private static func humanBytes(_ value: UInt64) -> String {
        byteFormatter.string(fromByteCount: Int64(clamping: value))
    }
}

private struct LogSectionView: View {
    @ObservedObject var logStore: LogStore
    let onClear: () -> Void

    @State private var logsExpanded = false

    var body: some View {
        Section {
            DisclosureGroup(isExpanded: $logsExpanded) {
                LogConsoleView(entries: logStore.entries, onClear: onClear)
                    .frame(height: 260)
                    .padding(.vertical, 4)
            } label: {
                HStack {
                    Text("Live log")
                    Spacer()
                    Text("\(logStore.entries.count) lines")
                        .font(.caption)
                        .monospacedDigit()
                        .foregroundStyle(.secondary)
                }
            }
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
                .monospacedDigit()
                .lineLimit(1)
                .minimumScaleFactor(0.7)
            Text(title)
                .font(.caption2)
                .foregroundStyle(.secondary)
        }
    }
}