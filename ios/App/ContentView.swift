import SwiftUI

struct ContentView: View {
    @ObservedObject var model: AppModel
    @Environment(\.dynamicTypeSize) private var dynamicTypeSize

    @State private var showingCustomTuning = false
    @State private var showingSetupGuide = false
    @State private var showingStrategyTester = false
    @State private var copiedTitle: String?
    @State private var showAllStats = false
    @State private var toastText: String?
    @State private var toastToken = UUID()
    @State private var showCustomDNSInput = false
    @State private var customDNSDraft = ""
    @State private var customDNSError: String?
    @FocusState private var dnsFieldFocused: Bool

    var body: some View {
        NavigationStack {
            Form {
                failureBanner
                headerSection
                portsSection
                statsSection
                strategySection
                dnsSection
                keepAliveSection
                LogSectionView(logStore: model.logStore) {
                    model.clearLogs()
                }
            }
            .scrollDismissesKeyboard(.interactively)
            .navigationTitle("iosdpi")
            .toolbar {
                ToolbarItem(placement: .topBarTrailing) {
                    ShareLink(item: diagnosticsText) {
                        Image(systemName: "square.and.arrow.up")
                            .accessibilityLabel("Share diagnostics")
                    }
                }
                ToolbarItemGroup(placement: .keyboard) {
                    Spacer()
                    Button("Done") {
                        dnsFieldFocused = false
                    }
                }
            }
            .onAppear {
                if customDNSDraft.isEmpty && !model.customDNSServer.isEmpty {
                    customDNSDraft = model.customDNSServer
                }
                if model.dnsProvider == .custom {
                    showCustomDNSInput = true
                }
            }
            .onChangeCompat(of: model.dnsProvider) { provider in
                showCustomDNSInput = (provider == .custom)
                if provider == .custom && !model.customDNSServer.isEmpty {
                    customDNSDraft = model.customDNSServer
                }
            }
            .onChangeCompat(of: model.customDNSServer) { updated in
                if !updated.isEmpty {
                    customDNSDraft = updated
                }
            }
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
            .overlay(alignment: .bottom) {
                toastOverlay
            }
        }
    }

    // MARK: - Failure banner

    @ViewBuilder
    private var failureBanner: some View {
        if model.hasStatusError && !model.isRunning {
            Section {
                HStack(alignment: .top, spacing: 10) {
                    Image(systemName: "exclamationmark.triangle.fill")
                        .foregroundStyle(.red)
                        .accessibilityHidden(true)
                    VStack(alignment: .leading, spacing: 3) {
                        Text("Proxy could not start")
                            .font(.subheadline.weight(.semibold))
                        Text(model.statusText)
                            .font(.caption)
                            .foregroundStyle(.secondary)
                        Button("Open Setup Guide") { showingSetupGuide = true }
                            .font(.caption.weight(.semibold))
                            .buttonStyle(.borderless)
                    }
                    Spacer(minLength: 4)
                }
                .padding(.vertical, 2)
            }
        }
    }

    // MARK: - Header

    private var headerSection: some View {
        Section {
            HStack(spacing: 12) {
                Circle()
                    .fill(statusColor)
                    .frame(width: 10, height: 10)
                    .accessibilityHidden(true)

                VStack(alignment: .leading, spacing: 3) {
                    HStack(spacing: 6) {
                        Text(model.statusText)
                            .font(.headline)
                            .foregroundStyle(.primary)
                        if !uptimeText.isEmpty {
                            Text(uptimeText)
                                .font(.caption.weight(.medium))
                                .foregroundStyle(.secondary)
                                .monospacedDigit()
                        }
                    }
                    Text("iosdpi \(model.versionText) · \(model.selectedPreset.displayName) · \(model.dnsSummaryText)")
                        .font(.footnote)
                        .foregroundStyle(.secondary)
                        .lineLimit(2)
                }
                Spacer(minLength: 8)
            }
            .padding(.vertical, 2)
            .accessibilityElement(children: .combine)
        }
    }

    private var statusColor: Color {
        if model.isTransitioning { return .orange }
        if model.hasStatusError { return .red }
        if model.isRunning { return .green }
        return .secondary
    }

    private var uptimeText: String {
        let seconds = model.uptimeSeconds
        guard seconds > 0 else { return "" }
        if seconds < 60 { return String(localized: "· \(seconds)s") }
        let minutes = seconds / 60
        if minutes < 60 { return String(localized: "· \(minutes)m \(seconds % 60)s") }
        return String(localized: "· \(minutes / 60)h \(minutes % 60)m")
    }

    // MARK: - Ports

    private var portsSection: some View {
        Section {
            CopyableValueRow(title: String(localized: "Server"), value: "127.0.0.1", copiedTitle: $copiedTitle)
            CopyableValueRow(title: String(localized: "HTTP port"), value: "\(model.httpPort)", copiedTitle: $copiedTitle)
            CopyableValueRow(
                title: String(localized: "PAC URL"),
                value: model.pacURL,
                subtitle: "PAC port \(model.pacPort)",
                copiedTitle: $copiedTitle
            )
            CopyableValueRow(title: String(localized: "SOCKS5"), value: "\(model.socksPort)", copiedTitle: $copiedTitle)
        } header: {
            Text("Ports")
        } footer: {
            Text("All listeners bind to 127.0.0.1 only.")
        }
    }

    // MARK: - Stats

    private var primaryStats: [StatItem] {
        [
            StatItem(title: String(localized: "Connections"), value: "\(model.stats.connections_total)"),
            StatItem(title: String(localized: "Active"), value: "\(model.stats.connections_active)"),
            StatItem(title: String(localized: "Bytes up"), value: Self.humanBytes(model.stats.bytes_up)),
            StatItem(title: String(localized: "Desync applied"), value: "\(model.stats.desync_applied)")
        ]
    }

    private var secondaryStats: [StatItem] {
        [
            StatItem(title: String(localized: "Bytes down"), value: Self.humanBytes(model.stats.bytes_down)),
            StatItem(title: String(localized: "TLS SNI parsed"), value: "\(model.stats.tls_sni_parsed)"),
            StatItem(title: String(localized: "Record splits"), value: "\(model.stats.tls_rec_split_applied)"),
            StatItem(title: String(localized: "TCP splits"), value: "\(model.stats.tcp_split_applied)"),
            StatItem(title: String(localized: "TTL disorders"), value: "\(model.stats.ttl_disorder_applied)"),
            StatItem(title: String(localized: "DNS hits / misses"), value: "\(model.stats.dns_cache_hits) / \(model.stats.dns_cache_misses)"),
            StatItem(title: String(localized: "DNS failures"), value: "\(model.stats.dns_failures)"),
            StatItem(title: String(localized: "Timeouts"), value: "\(model.stats.timeouts)"),
            StatItem(title: String(localized: "Failed"), value: "\(model.stats.connections_failed)")
        ]
    }

    private var statsSection: some View {
        Section("Live stats") {
            statGrid(primaryStats)

            Button {
                Haptics.selection()
                withAnimation(.easeInOut(duration: 0.2)) { showAllStats.toggle() }
            } label: {
                HStack {
                    Text(showAllStats ? String(localized: "Show less") : String(localized: "Show all stats"))
                    Spacer()
                    Image(systemName: showAllStats ? "chevron.up" : "chevron.down")
                }
                .font(.caption.weight(.semibold))
                .foregroundStyle(Color.accentColor)
                .contentShape(Rectangle())
            }
            .buttonStyle(.plain)

            if showAllStats {
                statGrid(secondaryStats)
            }
        }
    }

    private func statGrid(_ items: [StatItem]) -> some View {
        let columns = Array(
            repeating: GridItem(.flexible(), alignment: .leading),
            count: dynamicTypeSize.isAccessibilitySize ? 1 : 2
        )
        return LazyVGrid(columns: columns, alignment: .leading, spacing: 12) {
            ForEach(items) { item in
                StatCell(title: item.title, value: item.value)
            }
        }
        .padding(.vertical, 2)
    }

    // MARK: - Strategy

    private var strategySection: some View {
        Section {
            ForEach(Preset.allCases) { preset in
                Button {
                    Haptics.selection()
                    model.applyPreset(preset)
                    showToast("\(preset.displayName) applied")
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
        .disabled(model.isTransitioning)
    }

    // MARK: - DNS

    private var dnsPickerSelection: Binding<DNSProvider> {
        Binding(
            get: { showCustomDNSInput ? .custom : model.dnsProvider },
            set: { newProvider in
                Haptics.selection()
                selectDNSProvider(newProvider)
            }
        )
    }

    private var dnsSection: some View {
        Section {
            Picker("Active DNS", selection: dnsPickerSelection) {
                ForEach(DNSProvider.allCases) { provider in
                    Text(provider.displayName).tag(provider)
                }
            }

            if showCustomDNSInput || model.dnsProvider == .custom {
                HStack(spacing: 8) {
                    TextField("https://1.1.1.1/dns-query or 208.67.222.222:443", text: $customDNSDraft)
                        .font(.system(.subheadline, design: .monospaced))
                        .textInputAutocapitalization(.never)
                        .autocorrectionDisabled()
                        .keyboardType(.URL)
                        .submitLabel(.done)
                        .focused($dnsFieldFocused)
                        .onSubmit {
                            applyCustomDNS()
                        }
                        .onChangeCompat(of: customDNSDraft) { _ in
                            customDNSError = nil
                        }

                    Button("Apply") {
                        applyCustomDNS()
                    }
                    .buttonStyle(.bordered)
                    .controlSize(.small)
                    .disabled(customDNSDraft.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty)
                }

                let trimmedDraft = customDNSDraft.trimmingCharacters(in: .whitespacesAndNewlines)
                let liveValidation = trimmedDraft.isEmpty ? nil : DNSEndpointParser.validate(trimmedDraft)

                if let errorText = customDNSError ?? liveValidation?.errorMessage {
                    Label(errorText, systemImage: "exclamationmark.triangle.fill")
                        .font(.caption)
                        .foregroundStyle(.red)
                } else if case .valid(_, true, true) = liveValidation {
                    Label("Tip: IP-based DoH URLs (e.g. https://1.1.1.1/dns-query) work even if ISP DNS blocks the DoH domain.", systemImage: "info.circle")
                        .font(.caption)
                        .foregroundStyle(.secondary)
                }
            } else if let endpoint = model.dnsProvider.endpoint, !endpoint.isEmpty {
                Text(endpoint)
                    .font(.system(.caption, design: .monospaced))
                    .foregroundStyle(.secondary)
                    .lineLimit(1)
                    .truncationMode(.middle)
            }
        } header: {
            Text("DNS")
        } footer: {
            Text("Encrypted DoH or custom-port UDP DNS bypasses ISP port-53 blocking. Switching DNS flushes the cache immediately.")
        }
        .disabled(model.isTransitioning || model.isTesting)
    }

    private func selectDNSProvider(_ provider: DNSProvider) {
        if provider == .custom {
            showCustomDNSInput = true
            customDNSError = nil
            if customDNSDraft.isEmpty && !model.customDNSServer.isEmpty {
                customDNSDraft = model.customDNSServer
            }
            if DNSEndpointParser.validate(model.customDNSServer).isValid {
                model.selectDNSProvider(.custom)
                showToast("Custom DNS applied")
            } else {
                // Surface why the stored custom value is not active
                // instead of silently focusing an unexplained field.
                customDNSError = DNSEndpointParser.validate(model.customDNSServer).errorMessage
                dnsFieldFocused = true
            }
            return
        }

        showCustomDNSInput = false
        customDNSError = nil
        dnsFieldFocused = false
        model.selectDNSProvider(provider)
        showToast("\(provider.displayName) applied")
    }

    private func applyCustomDNS() {
        if let err = model.applyCustomDNS(customDNSDraft) {
            customDNSError = err
            Haptics.notify(.error)
        } else {
            customDNSError = nil
            customDNSDraft = model.customDNSServer
            dnsFieldFocused = false
            Haptics.notify(.success)
            showToast("Custom DNS applied")
        }
    }

    // MARK: - Keep-alive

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
            Text("Plays a silent audio loop so iOS keeps the proxy alive while you use another app. It mixes with your music and never ducks it.")
        }
    }

    // MARK: - Toast & diagnostics

    @ViewBuilder
    private var toastOverlay: some View {
        if let toastText {
            Text(toastText)
                .font(.footnote.weight(.medium))
                .padding(.horizontal, 14)
                .padding(.vertical, 9)
                .background(.regularMaterial, in: Capsule())
                .padding(.bottom, 84)
                .transition(.opacity.combined(with: .move(edge: .bottom)))
                .animation(.easeInOut(duration: 0.2), value: toastText)
                .allowsHitTesting(false)
        }
    }

    private func showToast(_ text: String) {
        let token = UUID()
        toastToken = token
        withAnimation(.easeInOut(duration: 0.2)) { toastText = text }
        Task { @MainActor in
            try? await Task.sleep(nanoseconds: 1_400_000_000)
            if toastToken == token {
                withAnimation(.easeInOut(duration: 0.2)) { toastText = nil }
            }
        }
    }

    private var diagnosticsText: String {
        var lines = [
            String(localized: "iosdpi diagnostics"),
            String(localized: "Version: \(model.versionText)"),
            String(localized: "Status: \(model.statusText)"),
            String(localized: "Preset: \(model.selectedPreset.displayName)"),
            String(localized: "DNS: \(model.dnsSummaryText)"),
            String(localized: "Ports: HTTP \(model.httpPort), SOCKS5 \(model.socksPort), PAC \(model.pacPort)"),
            "",
            String(localized: "Stats:")
        ]
        for item in primaryStats + secondaryStats {
            lines.append("  \(item.title): \(item.value)")
        }
        let recentLogs = model.logStore.joinedText
            .split(separator: "\n")
            .suffix(50)
            .joined(separator: "\n")
        if !recentLogs.isEmpty {
            lines += ["", String(localized: "Recent log:"), recentLogs]
        }
        return lines.joined(separator: "\n")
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

// MARK: - Supporting views

private struct StatItem: Identifiable {
    let title: String
    let value: String
    var id: String { title }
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
        .accessibilityElement(children: .combine)
        .accessibilityLabel("\(title): \(value)")
    }
}
