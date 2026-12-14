import SwiftUI
import UIKit

/// Draft-based editor: every control edits local state, Save copies it into
/// AppModel and marks the preset Custom, Cancel or swipe-dismiss leaves AppModel untouched.
struct CustomTuningView: View {
    @ObservedObject var model: AppModel
    @Environment(\.dismiss) private var dismiss
    @FocusState private var focusedField: Field?

    private enum Field: Hashable {
        case dnsServer
        case pacBypass
        case httpPort
        case socksPort
        case pacPort
    }

    @State private var ttl: Int
    @State private var ttlDelayMs: Int
    @State private var chunkDelayMs: Int
    @State private var tcpSplitCount: Int
    @State private var tlsRecordCount: Int
    @State private var splitOffset: Int
    @State private var initialWaitMs: Int
    @State private var padTarget: Int
    @State private var padEnabled: Bool
    @State private var fastRetransmit: Bool
    @State private var httpHostMixCase: Bool
    @State private var httpHostMixSpace: Bool
    @State private var oobInject: Bool
    @State private var verbose: Bool
    @State private var dnsProvider: DNSProvider
    @State private var customDNSServer: String
    @State private var pacBypass: String
    @State private var httpPortText: String
    @State private var socksPortText: String
    @State private var pacPortText: String
    @State private var showingImportConfig = false
    @State private var copiedShareTitle: String?
    @State private var copyToken = UUID()

    init(model: AppModel) {
        self.model = model
        _ttl = State(initialValue: model.ttl)
        _ttlDelayMs = State(initialValue: model.ttlDelayMs)
        _chunkDelayMs = State(initialValue: model.chunkDelayMs)
        _tcpSplitCount = State(initialValue: model.tcpSplitCount)
        _tlsRecordCount = State(initialValue: model.tlsRecordCount)
        _splitOffset = State(initialValue: model.splitOffset)
        _initialWaitMs = State(initialValue: model.initialWaitMs)
        _padTarget = State(initialValue: model.padTarget)
        _padEnabled = State(initialValue: model.padEnabled)
        _fastRetransmit = State(initialValue: model.fastRetransmit)
        _httpHostMixCase = State(initialValue: model.httpHostMixCase)
        _httpHostMixSpace = State(initialValue: model.httpHostMixSpace)
        _oobInject = State(initialValue: model.oobInject)
        _verbose = State(initialValue: model.verbose)
        _dnsProvider = State(initialValue: model.dnsProvider)
        _customDNSServer = State(initialValue: model.customDNSServer)
        _pacBypass = State(initialValue: model.pacBypass)
        _httpPortText = State(initialValue: "\(model.httpPort)")
        _socksPortText = State(initialValue: "\(model.socksPort)")
        _pacPortText = State(initialValue: "\(model.pacPort)")
    }

    var body: some View {
        NavigationStack {
            Form {
                Section {
                    Stepper(value: $ttl, in: 1...6) {
                        Text("TTL: \(ttl)").monospacedDigit()
                    }
                    Stepper(value: $ttlDelayMs, in: 1...20) {
                        Text("TTL delay: \(ttlDelayMs) ms").monospacedDigit()
                    }
                    Stepper(value: $chunkDelayMs, in: 0...10) {
                        Text("Chunk delay: \(chunkDelayMs) ms").monospacedDigit()
                    }
                    Stepper(value: $tcpSplitCount, in: 2...8) {
                        Text("TCP split count: \(tcpSplitCount)").monospacedDigit()
                    }
                    Stepper(value: $tlsRecordCount, in: 2...4) {
                        Text("TLS record count: \(tlsRecordCount)").monospacedDigit()
                    }
                    Stepper(value: $initialWaitMs, in: 10...1000, step: 10) {
                        Text("Initial wait: \(initialWaitMs) ms").monospacedDigit()
                    }
                } header: {
                    Text("Split tuning")
                } footer: {
                    Text("TCP split count is clamped by the core to 8 chunks. TLS record count splits the ClientHello into 2–4 valid records.")
                }

                Section {
                    VStack(alignment: .leading, spacing: 4) {
                        Text(splitOffset == 0 ? "Split offset: auto (SNI midpoint)" : "Split offset: \(splitOffset)")
                            .font(.subheadline)
                            .monospacedDigit()
                        Slider(
                            value: Binding(
                                get: { Double(splitOffset) },
                                set: { splitOffset = Int($0.rounded()) }
                            ),
                            in: 0...2048,
                            step: 1
                        )
                    }
                    VStack(alignment: .leading, spacing: 4) {
                        Text(padTarget == 0 ? "Pad target: auto (512)" : "Pad target: \(padTarget) bytes")
                            .font(.subheadline)
                            .monospacedDigit()
                        Slider(
                            value: Binding(
                                get: { Double(padTarget) },
                                set: { padTarget = Int($0.rounded()) }
                            ),
                            in: 0...2048,
                            step: 1
                        )
                    }
                } header: {
                    Text("Offsets and padding")
                }

                Section {
                    let inheritedBits = model.strategyBitsForSharing()

                    Toggle("TLS ClientHello padding", isOn: $padEnabled)
                    Toggle("Fast retransmit tail", isOn: $fastRetransmit)
                    Toggle("HTTP Host mixed case", isOn: $httpHostMixCase)
                    Toggle("HTTP Host extra space", isOn: $httpHostMixSpace)
                    Toggle("Inject MSG_OOB byte", isOn: $oobInject)
                    Toggle("Verbose logging", isOn: $verbose)
                    strategyBitRow(
                        title: String(localized: "TLS record split"),
                        isOn: inheritedBits.tlsRecordSplit
                    )
                    strategyBitRow(
                        title: String(localized: "TCP split"),
                        isOn: inheritedBits.tcpSplit
                    )
                    strategyBitRow(
                        title: String(localized: "TTL disorder"),
                        isOn: inheritedBits.ttlDisorder
                    )
                } header: {
                    Text("Features")
                } footer: {
                    Text("The last three rows are inherited from the last preset you picked and cannot be changed here; the split steppers above only take effect when the matching row is on.")
                }

                Section {
                    Picker("DNS provider", selection: $dnsProvider) {
                        ForEach(DNSProvider.allCases) { provider in
                            Text(provider.displayName).tag(provider)
                        }
                    }

                    if dnsProvider == .custom {
                        TextField("https://1.1.1.1/dns-query or 208.67.222.222:443", text: $customDNSServer)
                            .font(.system(.subheadline, design: .monospaced))
                            .textInputAutocapitalization(.never)
                            .autocorrectionDisabled()
                            .keyboardType(.URL)
                            .submitLabel(.done)
                            .focused($focusedField, equals: .dnsServer)

                        if let dnsValidationError {
                            Label(dnsValidationError, systemImage: "exclamationmark.triangle.fill")
                                .font(.footnote)
                                .foregroundStyle(.red)
                        } else if case .valid(_, true, true) = DNSEndpointParser.validate(customDNSServer) {
                            Label("Tip: IP-based DoH URLs (e.g. https://1.1.1.1/dns-query) work even if ISP DNS blocks the DoH domain.", systemImage: "info.circle")
                                .font(.footnote)
                                .foregroundStyle(.secondary)
                        }
                    } else {
                        Text(dnsProvider.subtitle)
                            .font(.caption)
                            .foregroundStyle(.secondary)
                    }
                } header: {
                    Text("DNS")
                } footer: {
                    Text("Choose System Default, an encrypted DoH provider, or Custom DoH (https://…) / UDP (ip or ip:port).")
                }

                Section {
                    TextField("localhost,127.0.0.1", text: $pacBypass)
                        .textInputAutocapitalization(.never)
                        .autocorrectionDisabled()
                        .submitLabel(.done)
                        .focused($focusedField, equals: .pacBypass)

                    if let pacValidationError {
                        Label(pacValidationError, systemImage: "exclamationmark.triangle.fill")
                            .font(.footnote)
                            .foregroundStyle(.red)
                    }
                } header: {
                    Text("PAC bypass list")
                } footer: {
                    Text("Comma-separated domain suffixes that should go DIRECT instead of through the proxy.")
                }

                Section {
                    PortFieldRow(
                        label: "HTTP",
                        placeholder: "8080",
                        text: $httpPortText,
                        isValid: parsedHTTPPort != nil,
                        focus: $focusedField,
                        field: .httpPort
                    )
                    PortFieldRow(
                        label: "SOCKS5",
                        placeholder: "10808",
                        text: $socksPortText,
                        isValid: parsedSOCKSPort != nil,
                        focus: $focusedField,
                        field: .socksPort
                    )
                    PortFieldRow(
                        label: "PAC",
                        placeholder: "8081",
                        text: $pacPortText,
                        isValid: parsedPACPort != nil,
                        focus: $focusedField,
                        field: .pacPort
                    )

                    if let validationError = portValidationError {
                        Label(validationError, systemImage: "exclamationmark.triangle.fill")
                            .font(.footnote)
                            .foregroundStyle(.red)
                    }
                } header: {
                    Text("Listener ports")
                } footer: {
                    Text("1024–65535, all different. Saving while the engine is running restarts it so the new listeners bind.")
                }

                Section {
                    Button {
                        copyShareValue(draftShareLink, title: "Share link")
                    } label: {
                        shareRow(title: String(localized: "Copy Share Link"), systemImage: "link", isCopied: copiedShareTitle == "Share link")
                    }
                    .disabled(validatedDraftConfig == nil)

                    ShareLink(item: draftShareLink) {
                        shareRow(title: String(localized: "Share…"), systemImage: "square.and.arrow.up", isCopied: false)
                    }
                    .disabled(validatedDraftConfig == nil)

                    Button {
                        copyShareValue(draftShareJSON, title: "JSON")
                    } label: {
                        shareRow(title: "Copy JSON", systemImage: "doc.text", isCopied: copiedShareTitle == "JSON")
                    }
                    .disabled(validatedDraftConfig == nil)

                    Button {
                        showingImportConfig = true
                    } label: {
                        shareRow(title: String(localized: "Import Config…"), systemImage: "tray.and.arrow.down", isCopied: false)
                    }
                } header: {
                    Text("Share configuration")
                } footer: {
                    if validatedDraftConfig == nil {
                        Text("Export uses the values edited above. Fix the highlighted ports or DNS first, then sharing is available. Importing a config validates it, then applies it like Save and restarts the engine if it is running.")
                    } else {
                        Text("The share link is a compact iosdpi:// link; the JSON is human-readable for GitHub issues. Export uses the values edited above (tap Save to keep them). Importing validates the config, then applies it like Save and restarts the engine if it is running.")
                    }
                }

                Section {
                    Button(role: .destructive) {
                        resetToDefaults()
                    } label: {
                        HStack {
                            Spacer()
                            Label("Reset Defaults", systemImage: "arrow.counterclockwise")
                            Spacer()
                        }
                    }
                } footer: {
                    Text("Restores engine defaults and ports 8080 / 10808 / 8081 in this draft. Tap Save to apply, or Cancel to discard.")
                }
            }
            .scrollDismissesKeyboard(.interactively)
            .navigationTitle("Custom tuning")
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .cancellationAction) {
                    Button("Cancel") {
                        dismiss()
                    }
                }
                ToolbarItem(placement: .confirmationAction) {
                    Button("Save") {
                        save()
                    }
                    .disabled(validatedPorts == nil || dnsValidationError != nil || pacValidationError != nil || model.isTransitioning)
                }
                ToolbarItemGroup(placement: .keyboard) {
                    Spacer()
                    Button("Done") {
                        focusedField = nil
                    }
                }
            }
            .sheet(isPresented: $showingImportConfig) {
                ConfigImportView(model: model) { config in
                    if model.applyShareableConfig(config) == nil {
                        dismiss()
                        return true
                    }
                    Haptics.notify(.error)
                    return false
                }
            }
        }
    }

    private var dnsValidationError: String? {
        guard dnsProvider == .custom else { return nil }
        return DNSEndpointParser.validate(customDNSServer).errorMessage
    }

    /// Mirrors ShareableConfig validation so an over-long or control-byte
    /// PAC bypass list is rejected visibly instead of being silently
    /// truncated by the C setter on Save.
    private var pacValidationError: String? {
        let trimmed = pacBypass.trimmingCharacters(in: .whitespacesAndNewlines)
        if trimmed.utf8.count > 511 {
            return String(localized: "PAC bypass list is too long (max 511 characters).")
        }
        if trimmed.unicodeScalars.contains(where: { $0.value < 0x20 || $0.value == 0x7f }) {
            return String(localized: "PAC bypass list cannot contain line breaks or control characters.")
        }
        return nil
    }

    private func strategyBitRow(title: String, isOn: Bool) -> some View {
        HStack {
            Text(title)
                .foregroundStyle(.secondary)
            Spacer()
            Text(isOn ? String(localized: "On") : String(localized: "Off"))
                .foregroundStyle(.secondary)
        }
        .accessibilityElement(children: .combine)
    }

    // MARK: - Share configuration

    /// Shareable snapshot of this draft, including strategy bits inherited
    /// from the active preset. Invalid ports are represented as 0 so the
    /// validated config (and therefore export) stays unavailable until fixed.
    private var draftShareableConfig: ShareableConfig {
        let bits = model.strategyBitsForSharing()
        return ShareableConfig(
            ttl: ttl,
            ttlDelayMs: ttlDelayMs,
            chunkDelayMs: chunkDelayMs,
            tcpSplitCount: tcpSplitCount,
            tlsRecordCount: tlsRecordCount,
            splitOffset: splitOffset,
            initialWaitMs: initialWaitMs,
            padTarget: padTarget,
            padEnabled: padEnabled,
            fastRetransmit: fastRetransmit,
            httpHostMixCase: httpHostMixCase,
            httpHostMixSpace: httpHostMixSpace,
            oobInject: oobInject,
            verbose: verbose,
            tlsRecordSplit: bits.tlsRecordSplit,
            tcpSplit: bits.tcpSplit,
            ttlDisorder: bits.ttlDisorder,
            dnsProvider: dnsProvider.rawValue,
            customDNSServer: customDNSServer,
            pacBypass: pacBypass,
            httpPort: parsedHTTPPort.map { Int($0) } ?? 0,
            socksPort: parsedSOCKSPort.map { Int($0) } ?? 0,
            pacPort: parsedPACPort.map { Int($0) } ?? 0
        )
    }

    private var validatedDraftConfig: ShareableConfig? {
        try? draftShareableConfig.validated { candidate in
            DNSEndpointParser.validate(candidate).errorMessage
        }
    }

    private var draftShareLink: String {
        validatedDraftConfig.flatMap { try? $0.shareLink() } ?? ""
    }

    private var draftShareJSON: String {
        validatedDraftConfig.flatMap { try? $0.jsonString(pretty: true) } ?? ""
    }

    @ViewBuilder
    private func shareRow(title: String, systemImage: String, isCopied: Bool) -> some View {
        HStack {
            Label(title, systemImage: systemImage)
            Spacer()
            if isCopied {
                Image(systemName: "checkmark.circle.fill")
                    .foregroundStyle(.green)
                    .accessibilityHidden(true)
            }
        }
        .contentShape(Rectangle())
    }

    private func copyShareValue(_ value: String, title: String) {
        guard validatedDraftConfig != nil, !value.isEmpty else {
            Haptics.notify(.error)
            return
        }
        UIPasteboard.general.string = value
        Haptics.impact(.light)
        let token = UUID()
        copyToken = token
        withAnimation(.easeInOut(duration: 0.15)) {
            copiedShareTitle = title
        }
        Task { @MainActor in
            try? await Task.sleep(nanoseconds: 1_500_000_000)
            if copyToken == token && copiedShareTitle == title {
                withAnimation(.easeInOut(duration: 0.15)) {
                    copiedShareTitle = nil
                }
            }
        }
    }

    private var parsedHTTPPort: UInt16? {
        Self.parsePort(httpPortText)
    }

    private var parsedSOCKSPort: UInt16? {
        Self.parsePort(socksPortText)
    }

    private var parsedPACPort: UInt16? {
        Self.parsePort(pacPortText)
    }

    private var portValidationError: String? {
        if parsedHTTPPort == nil {
            return String(localized: "HTTP port must be a number between 1024 and 65535.")
        }
        if parsedSOCKSPort == nil {
            return String(localized: "SOCKS5 port must be a number between 1024 and 65535.")
        }
        if parsedPACPort == nil {
            return String(localized: "PAC port must be a number between 1024 and 65535.")
        }
        if let http = parsedHTTPPort, let socks = parsedSOCKSPort, let pac = parsedPACPort,
           Set([http, socks, pac]).count != 3 {
            return String(localized: "HTTP, SOCKS5, and PAC ports must all be different.")
        }
        return nil
    }

    private var validatedPorts: (http: UInt16, socks: UInt16, pac: UInt16)? {
        guard let http = parsedHTTPPort,
              let socks = parsedSOCKSPort,
              let pac = parsedPACPort,
              Set([http, socks, pac]).count == 3 else {
            return nil
        }
        return (http, socks, pac)
    }

    private static func parsePort(_ raw: String) -> UInt16? {
        let trimmed = raw.trimmingCharacters(in: .whitespacesAndNewlines)
        guard let port = UInt16(trimmed), (1024...65535).contains(port) else {
            return nil
        }
        return port
    }

    private func resetToDefaults() {
        focusedField = nil
        let defaults = CoreBridge.shared.makeDefaultConfig()
        ttl = Int(defaults.ttl)
        ttlDelayMs = Int(defaults.ttl_delay_ms)
        chunkDelayMs = Int(defaults.chunk_delay_ms)
        tcpSplitCount = Int(defaults.tcp_split_count)
        tlsRecordCount = Int(defaults.tls_record_count)
        splitOffset = Int(defaults.split_offset)
        initialWaitMs = Int(defaults.initial_wait_ms)
        padTarget = Int(defaults.pad_target)
        padEnabled = defaults.pad_enable
        fastRetransmit = defaults.fast_retransmit_tail
        httpHostMixCase = defaults.http_host_mix_case
        httpHostMixSpace = defaults.http_host_mix_space
        oobInject = defaults.oob_inject
        verbose = defaults.verbose
        dnsProvider = .system
        customDNSServer = ""
        pacBypass = CoreBridge.shared.pacBypass(in: defaults)
        httpPortText = "\(defaults.http_port)"
        socksPortText = "\(defaults.socks_port)"
        pacPortText = "\(defaults.pac_port)"
        Haptics.impact(.light)
    }

    private func save() {
        guard let ports = validatedPorts, dnsValidationError == nil,
              pacValidationError == nil else {
            Haptics.notify(.error)
            return
        }
        focusedField = nil

        model.ttl = ttl
        model.ttlDelayMs = ttlDelayMs
        model.chunkDelayMs = chunkDelayMs
        model.tcpSplitCount = tcpSplitCount
        model.tlsRecordCount = tlsRecordCount
        model.splitOffset = splitOffset
        model.initialWaitMs = initialWaitMs
        model.padTarget = padTarget
        model.padEnabled = padEnabled
        model.fastRetransmit = fastRetransmit
        model.httpHostMixCase = httpHostMixCase
        model.httpHostMixSpace = httpHostMixSpace
        model.oobInject = oobInject
        model.verbose = verbose
        if dnsProvider == .custom,
           case .valid(let normalized, _, _) = DNSEndpointParser.validate(customDNSServer) {
            model.customDNSServer = normalized
        }
        model.dnsProvider = dnsProvider
        model.pacBypass = pacBypass.trimmingCharacters(in: .whitespacesAndNewlines)
        model.httpPort = ports.http
        model.socksPort = ports.socks
        model.pacPort = ports.pac
        model.commitCustomTuning()
        if !model.isRunning {
            Haptics.notify(.success)
        }
        dismiss()
    }
}

/// Paste-and-validate import sheet. Validation is strict; nothing is
/// applied until the user taps Apply after seeing the preview.
private struct ConfigImportView: View {
    let model: AppModel
    var onApply: (ShareableConfig) -> Bool
    @Environment(\.dismiss) private var dismiss

    @State private var input = ""
    @State private var errorMessage: String?
    @State private var validatedConfig: ShareableConfig?

    var body: some View {
        NavigationStack {
            Form {
                Section {
                    TextEditor(text: $input)
                        .font(.system(.caption, design: .monospaced))
                        .frame(height: 180)
                        .textInputAutocapitalization(.never)
                        .autocorrectionDisabled()
                } header: {
                    Text("Share link or JSON")
                } footer: {
                    Text("Paste an iosdpi:// share link or the JSON exported from Custom tuning. Surrounding blank lines are ignored.")
                }

                Section {
                    HStack(spacing: 12) {
                        Button {
                            pasteFromClipboard()
                        } label: {
                            Label("Paste from Clipboard", systemImage: "doc.on.doc")
                        }

                        Spacer()

                        Button {
                            validateInput()
                        } label: {
                            Label("Validate", systemImage: "checkmark.seal")
                        }
                        .disabled(input.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty)
                    }

                    if let errorMessage {
                        Label(errorMessage, systemImage: "exclamationmark.triangle.fill")
                            .font(.footnote)
                            .foregroundStyle(.red)
                    }
                } footer: {
                    Text("Validate first, check the preview, then apply. Applying works like Save: it becomes the Custom preset and restarts the engine if it is running.")
                }

                if let config = validatedConfig {
                    Section("Preview") {
                        previewRow(title: String(localized: "TTL"), value: String(localized: "\(config.ttl) · delay \(config.ttlDelayMs) ms"))
                        previewRow(title: String(localized: "Splits"), value: String(localized: "TCP ×\(config.tcpSplitCount) · TLS records ×\(config.tlsRecordCount)"))
                        previewRow(title: String(localized: "Delays"), value: String(localized: "Chunk \(config.chunkDelayMs) ms · initial wait \(config.initialWaitMs) ms"))
                        previewRow(
                            title: String(localized: "Ports"),
                            value: String(localized: "HTTP \(config.httpPort) · SOCKS5 \(config.socksPort) · PAC \(config.pacPort)")
                        )
                        previewRow(title: String(localized: "TLS record split"), value: config.tlsRecordSplit ? String(localized: "On") : String(localized: "Off"))
                        previewRow(title: String(localized: "TCP split"), value: config.tcpSplit ? String(localized: "On") : String(localized: "Off"))
                        previewRow(title: String(localized: "TTL disorder"), value: config.ttlDisorder ? String(localized: "On") : String(localized: "Off"))
                        previewRow(title: String(localized: "DNS"), value: dnsPreviewText(for: config))
                        if !config.pacBypass.isEmpty {
                            previewRow(title: String(localized: "PAC bypass"), value: config.pacBypass)
                        }

                        Button {
                            if onApply(config) {
                                dismiss()
                            }
                        } label: {
                            HStack {
                                Spacer()
                                Label("Apply Configuration", systemImage: "checkmark")
                                Spacer()
                            }
                        }
                        .disabled(model.isTransitioning)
                    }
                }
            }
            .scrollDismissesKeyboard(.interactively)
            .navigationTitle("Import config")
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .cancellationAction) {
                    Button("Cancel") {
                        dismiss()
                    }
                }
            }
            .onChangeCompat(of: input) { _ in
                validatedConfig = nil
                errorMessage = nil
            }
        }
    }

    private func previewRow(title: String, value: String) -> some View {
        HStack(alignment: .firstTextBaseline, spacing: 12) {
            Text(title)
                .foregroundStyle(.secondary)
            Spacer(minLength: 12)
            Text(value)
                .font(.system(.subheadline, design: .monospaced))
                .multilineTextAlignment(.trailing)
        }
    }

    private func dnsPreviewText(for config: ShareableConfig) -> String {
        let name = DNSProvider(rawValue: config.dnsProvider)?.displayName ?? config.dnsProvider
        if config.dnsProvider == DNSProvider.custom.rawValue {
            return String(localized: "\(name) (\(config.customDNSServer))")
        }
        return name
    }

    private func pasteFromClipboard() {
        guard let clipboard = UIPasteboard.general.string,
              !clipboard.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty else {
            errorMessage = String(localized: "Clipboard is empty. Copy a share link or JSON first.")
            Haptics.notify(.error)
            return
        }
        input = clipboard
        errorMessage = nil
        validatedConfig = nil
    }

    private func validateInput() {
        switch model.parseShareableConfig(input) {
        case .success(let config):
            validatedConfig = config
            errorMessage = nil
            Haptics.impact(.light)
        case .failure(let error):
            validatedConfig = nil
            errorMessage = error.userMessage
            Haptics.notify(.error)
        }
    }
}

private struct PortFieldRow<Field: Hashable>: View {
    let label: String
    let placeholder: String
    @Binding var text: String
    let isValid: Bool
    var focus: FocusState<Field?>.Binding
    let field: Field

    var body: some View {
        HStack {
            Text(label)
            Spacer()
            TextField(placeholder, text: $text)
                .keyboardType(.numberPad)
                .multilineTextAlignment(.trailing)
                .font(.system(.body, design: .monospaced))
                .monospacedDigit()
                .foregroundStyle(isValid ? Color.primary : Color.red)
                .frame(maxWidth: 110)
                .focused(focus, equals: field)
        }
    }
}
