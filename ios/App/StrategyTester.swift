import Combine
import Foundation
import SwiftUI
import UIKit

struct TestResult: Identifiable, Equatable, Sendable {
    let id = UUID()
    let preset: Preset
    let url: String
    let passed: Bool
    let latencyMs: Int
    let errorText: String
    let detail: String

    var presetName: String {
        preset.displayName
    }
}

/// Runs each selected preset against each URL through the local proxy.
/// Requests are sequential so a failure cannot be blamed on concurrency.
@MainActor
final class StrategyTester: ObservableObject {
    @Published private(set) var results: [TestResult] = []
    @Published private(set) var isRunning = false

    private let baseConfig: dpi_config_t?

    init(baseConfig: dpi_config_t? = nil) {
        self.baseConfig = baseConfig
    }

    func run(urls: [String],
             presets: [Preset],
             proxyPort: UInt16,
             onProgress: @escaping @MainActor (Int, Int, String) -> Void,
             onResult: (@MainActor (TestResult) -> Void)? = nil) async -> [TestResult] {
        let total = max(presets.count * urls.count, 1)
        var completed = 0
        var output: [TestResult] = []

        isRunning = true
        results = []

        for preset in presets {
            if Task.isCancelled { break }

            var cfg: dpi_config_t
            if preset == .custom, let baseConfig {
                cfg = baseConfig
            } else {
                cfg = CoreBridge.shared.makeDefaultConfig()
                if let baseConfig {
                    cfg.http_port = baseConfig.http_port
                    cfg.socks_port = baseConfig.socks_port
                    cfg.pac_port = baseConfig.pac_port
                    cfg.verbose = baseConfig.verbose
                    CoreBridge.shared.setDNSServer(CoreBridge.shared.dnsServer(in: baseConfig), in: &cfg)
                    CoreBridge.shared.setPACBypass(CoreBridge.shared.pacBypass(in: baseConfig), in: &cfg)
                }
                _ = CoreBridge.shared.applyPreset(rawValue: preset.rawValue, to: &cfg)
            }
            cfg.preset = Int32(preset.rawValue)

            let rc = CoreBridge.shared.update(config: cfg)
            if rc != 0 {
                onProgress(completed, total, String(localized: "\(preset.displayName): config update failed (\(rc))"))
                // Probing now would attribute results to the wrong preset:
                // record failures for this preset's URLs and move on.
                for url in urls {
                    if Task.isCancelled { break }
                    let result = TestResult(
                        preset: preset,
                        url: url,
                        passed: false,
                        latencyMs: 0,
                        errorText: String(localized: "Config update failed (\(rc))"),
                        detail: ""
                    )
                    output.append(result)
                    completed += 1
                    onResult?(result)
                }
                continue
            }

            // Give the engine a moment to pick up the new strategy.
            try? await Task.sleep(nanoseconds: 150_000_000)

            for url in urls {
                if Task.isCancelled { break }
                onProgress(completed, total, String(localized: "\(preset.displayName) · \(url)"))

                let probe = await Self.probe(urlString: url, proxyPort: proxyPort)
                if Task.isCancelled { break }

                let result = TestResult(
                    preset: preset,
                    url: url,
                    passed: probe.passed,
                    latencyMs: probe.latencyMs,
                    errorText: probe.errorText,
                    detail: probe.detail
                )
                output.append(result)
                completed += 1
                onResult?(result)
                onProgress(completed, total, String(localized: "\(preset.displayName) · \(url)"))
            }
        }

        results = output
        isRunning = false
        return output
    }

    // MARK: - One request

    private struct ProbeOutcome: Sendable {
        let passed: Bool
        let latencyMs: Int
        let errorText: String
        let detail: String
    }

    nonisolated private static func probe(urlString: String, proxyPort: UInt16) async -> ProbeOutcome {
        guard let url = URL(string: urlString),
              let scheme = url.scheme?.lowercased(),
              scheme == "http" || scheme == "https" else {
            return ProbeOutcome(passed: false, latencyMs: 0,
                                errorText: String(localized: "Invalid URL (use http:// or https://)"),
                                detail: "")
        }

        let configuration = URLSessionConfiguration.ephemeral
        let proxy: [AnyHashable: Any] = [
            "HTTPEnable": 1,
            "HTTPProxy": "127.0.0.1",
            "HTTPPort": Int(proxyPort),
            "HTTPSEnable": 1,
            "HTTPSProxy": "127.0.0.1",
            "HTTPSPort": Int(proxyPort),
            "ProxyAutoConfigEnable": 0
        ]
        configuration.connectionProxyDictionary = proxy
        // 10s first-byte / 15s total bounds an unreachable (blackholed)
        // probe so a 12-URL x 6-preset run stays practical; identical for
        // every preset/URL, so comparisons stay fair.
        let requestTimeout = 10.0
        configuration.timeoutIntervalForRequest = requestTimeout
        configuration.timeoutIntervalForResource = 15
        configuration.waitsForConnectivity = false
        configuration.requestCachePolicy = .reloadIgnoringLocalCacheData
        configuration.urlCache = nil

        let session = URLSession(configuration: configuration)
        defer { session.finishTasksAndInvalidate() }

        var request = URLRequest(url: url)
        request.httpMethod = "GET"
        request.cachePolicy = .reloadIgnoringLocalCacheData
        request.timeoutInterval = requestTimeout

        let started = Date()
        do {
            let (data, response) = try await session.data(for: request)
            let latency = Int(Date().timeIntervalSince(started) * 1000)
            let status = (response as? HTTPURLResponse)?.statusCode ?? 0
            let passed = (200..<400).contains(status)
            if passed {
                return ProbeOutcome(passed: true, latencyMs: latency,
                                    errorText: "",
                                    detail: String(localized: "HTTP \(status) · \(data.count) bytes"))
            }
            return ProbeOutcome(passed: false, latencyMs: latency,
                                errorText: String(localized: "HTTP \(status)"),
                                detail: "\(data.count) bytes")
        } catch {
            let latency = Int(Date().timeIntervalSince(started) * 1000)
            let nsError = error as NSError
            if nsError.domain == NSURLErrorDomain {
                let name = errorName(for: nsError.code)
                return ProbeOutcome(passed: false, latencyMs: latency,
                                    errorText: String(localized: "\(name) (\(nsError.code)): \(nsError.localizedDescription)"),
                                    detail: "")
            }
            return ProbeOutcome(passed: false, latencyMs: latency,
                                errorText: String(localized: "\(nsError.domain) \(nsError.code): \(nsError.localizedDescription)"),
                                detail: "")
        }
    }

    nonisolated private static func errorName(for code: Int) -> String {
        switch code {
        case -1001: return "timedOut"
        case -1002: return "unsupportedURL"
        case -1003: return "cannotFindHost"
        case -1004: return "cannotConnectToHost"
        case -1005: return "networkConnectionLost"
        case -1006: return "dnsLookupFailed"
        case -1007: return "httpTooManyRedirects"
        case -1009: return "notConnectedToInternet"
        case -1011: return "badServerResponse"
        case -1015: return "cannotDecodeRawData"
        case -1016: return "cannotDecodeContentData"
        case -1017: return "cannotParseResponse"
        case -1020: return "dataNotAllowed"
        case -1200: return "secureConnectionFailed"
        case -1201: return "serverCertificateHasBadDate"
        case -1202: return "serverCertificateUntrusted"
        case -1203: return "serverCertificateHasUnknownRoot"
        case -1204: return "serverCertificateNotYetValid"
        case -1205: return "clientCertificateRejected"
        case -1206: return "clientCertificateRequired"
        default: return "NSURLError"
        }
    }
}

/// Predefined Strategy Tester URL lists per region: 2 non-blocked control
/// sites first (reachable under every preset; if a control fails, the
/// network/DNS is at fault, not the preset), then 10 widely reported
/// blocked sites for that region. URLs are code constants, not localized.
enum TesterRegionList: String, CaseIterable, Identifiable {
    case turkey
    case russia
    case china

    var id: String { rawValue }

    var displayName: String {
        switch self {
        case .turkey:
            return String(localized: "Turkey (12 URLs)")
        case .russia:
            return String(localized: "Russia (12 URLs)")
        case .china:
            return String(localized: "China (12 URLs)")
        }
    }

    var urls: [String] {
        switch self {
        case .turkey:
            return [
                "https://example.com",
                "https://cloudflare.com",
                "https://discord.com",
                "https://pornhub.com",
                "https://jav.guru",
                "https://pastebin.com",
                "https://roblox.com",
                "https://xhamster.com",
                "https://xvideos.com",
                "https://dailymotion.com",
                "https://archive.org",
                "https://medium.com"
            ]
        case .russia:
            return [
                "https://example.com",
                "https://cloudflare.com",
                "https://discord.com",
                "https://facebook.com",
                "https://instagram.com",
                "https://linkedin.com",
                "https://x.com",
                "https://signal.org",
                "https://pornhub.com",
                "https://meduza.io",
                "https://dw.com",
                "https://proton.me"
            ]
        case .china:
            return [
                "https://example.com",
                "https://cloudflare.com",
                "https://google.com",
                "https://youtube.com",
                "https://facebook.com",
                "https://x.com",
                "https://instagram.com",
                "https://en.wikipedia.org",
                "https://signal.org",
                "https://telegram.org",
                "https://dropbox.com",
                "https://bbc.com"
            ]
        }
    }
}

// MARK: - View

struct StrategyTesterView: View {
    @ObservedObject var model: AppModel
    var isPresentedAsSheet = false

    @Environment(\.dismiss) private var dismiss
    @FocusState private var urlFieldFocused: Bool

    @State private var newURLText = ""
    @State private var urlValidationError: String?
    @State private var selectedPresets: Set<Preset> = Set(Preset.allCases)
    @State private var copiedResults = false

    var body: some View {
        Form {
            dnsSection
            urlsSection
            presetsSection
            runSection
            resultsSection
            exportSection
        }
        .scrollDismissesKeyboard(.interactively)
        .navigationTitle("Strategy Tester")
        .navigationBarTitleDisplayMode(.inline)
        .toolbar {
            if isPresentedAsSheet {
                ToolbarItem(placement: .confirmationAction) {
                    Button("Done") {
                        dismiss()
                    }
                }
            }
            ToolbarItemGroup(placement: .keyboard) {
                Spacer()
                Button("Done") {
                    urlFieldFocused = false
                }
            }
        }
    }

    private var availableDNSProviders: [DNSProvider] {
        DNSProvider.allCases.filter {
            $0 != .custom || DNSEndpointParser.validate(model.customDNSServer).isValid
        }
    }

    private var dnsSection: some View {
        Section {
            Picker(
                "Active DNS",
                selection: Binding(
                    get: { model.dnsProvider },
                    set: { newProvider in
                        Haptics.selection()
                        model.selectDNSProvider(newProvider)
                    }
                )
            ) {
                ForEach(availableDNSProviders) { provider in
                    Text(provider.displayName).tag(provider)
                }
            }
            .disabled(model.isTesting)

            if model.dnsProvider == .custom && !model.customDNSServer.isEmpty {
                Text(model.customDNSServer)
                    .font(.system(.caption, design: .monospaced))
                    .foregroundStyle(.secondary)
                    .lineLimit(1)
                    .truncationMode(.middle)
            } else if let endpoint = model.dnsProvider.endpoint, !endpoint.isEmpty {
                Text(endpoint)
                    .font(.system(.caption, design: .monospaced))
                    .foregroundStyle(.secondary)
            }
        } header: {
            Text("DNS")
        } footer: {
            Text("Tests run with the selected DNS active. Configure a custom DoH or UDP endpoint on the main screen.")
        }
    }

    private var urlsSection: some View {
        Section {
            HStack(spacing: 8) {
                TextField("https://example.com", text: $newURLText)
                    .font(.system(.subheadline, design: .monospaced))
                    .textInputAutocapitalization(.never)
                    .autocorrectionDisabled()
                    .keyboardType(.URL)
                    .submitLabel(.done)
                    .focused($urlFieldFocused)
                    .disabled(model.isTesting)
                    .onSubmit {
                        addURL()
                    }

                Button("Add") {
                    addURL()
                }
                .buttonStyle(.bordered)
                .controlSize(.small)
                .disabled(model.isTesting || newURLText.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty)
            }

            if let urlValidationError {
                Label(urlValidationError, systemImage: "exclamationmark.triangle.fill")
                    .font(.caption)
                    .foregroundStyle(.red)
            }

            if model.testerURLs.isEmpty {
                Text("Add at least one http:// or https:// URL to test.")
                    .font(.footnote)
                    .foregroundStyle(.secondary)
            } else {
                ForEach(model.testerURLs, id: \.self) { url in
                    HStack(spacing: 10) {
                        Text(url)
                            .font(.system(.footnote, design: .monospaced))
                            .lineLimit(1)
                            .truncationMode(.middle)
                            .foregroundStyle(.primary)
                        Spacer()
                        Button {
                            Haptics.impact(.light)
                            model.removeTesterURL(url)
                        } label: {
                            Image(systemName: "minus.circle.fill")
                                .foregroundStyle(.red)
                        }
                        .buttonStyle(.borderless)
                        .disabled(model.isTesting)
                        .accessibilityLabel("Remove \(url)")
                    }
                }
                .onDelete { offsets in
                    model.removeTesterURLs(at: offsets)
                }
            }

            Menu {
                ForEach(TesterRegionList.allCases) { region in
                    Button(region.displayName) {
                        Haptics.impact(.light)
                        urlValidationError = nil
                        model.replaceTesterURLs(with: region.urls)
                    }
                }
            } label: {
                Label("Load region list", systemImage: "globe")
            }
            .font(.footnote)
            .disabled(model.isTesting)

            if model.testerURLs != ["https://example.com"] {
                Button("Reset to example.com") {
                    Haptics.impact(.light)
                    urlValidationError = nil
                    model.resetTesterURLs()
                }
                .font(.footnote)
                .disabled(model.isTesting)
            }
        } header: {
            Text("Test URLs")
        } footer: {
            Text("Every request is probed sequentially through 127.0.0.1:\(model.httpPort). Scheme defaults to https:// if omitted. Region lists include 2 controls first; a full run may take several minutes if requests time out.")
        }
    }

    private var presetsSection: some View {
        Section {
            ForEach(Preset.allCases) { preset in
                Toggle(preset.displayName, isOn: binding(for: preset))
                    .disabled(model.isTesting)
            }
            HStack {
                Button("Select all") {
                    Haptics.selection()
                    selectedPresets = Set(Preset.allCases)
                }
                .buttonStyle(.borderless)
                .disabled(model.isTesting)

                Spacer()

                Button("Select none") {
                    Haptics.selection()
                    selectedPresets.removeAll()
                }
                .buttonStyle(.borderless)
                .disabled(model.isTesting)
            }
            .font(.footnote)
        } header: {
            Text("Presets")
        } footer: {
            Text("Custom tests the tuning saved in Custom Tuning. The original preset is restored when the run finishes unless you apply a passing preset.")
        }
    }

    private var runSection: some View {
        Section {
            if model.isTesting {
                Button(role: .destructive) {
                    model.stopStrategyTests()
                } label: {
                    HStack {
                        Spacer()
                        Label("Stop tests", systemImage: "stop.fill")
                            .fontWeight(.semibold)
                        Spacer()
                    }
                }

                VStack(alignment: .leading, spacing: 6) {
                    ProgressView(
                        value: Double(model.testerCompletedCount),
                        total: Double(max(model.testerTotalCount, 1))
                    )
                    Text(model.testerProgress)
                        .font(.caption)
                        .foregroundStyle(.secondary)
                        .lineLimit(2)
                }
                .padding(.vertical, 2)
            } else {
                Button {
                    urlFieldFocused = false
                    Haptics.impact(.light)
                    model.runStrategyTests(urls: model.testerURLs, presets: orderedSelection)
                } label: {
                    HStack {
                        Spacer()
                        Label("Run tests", systemImage: "play.fill")
                            .fontWeight(.semibold)
                        Spacer()
                    }
                }
                .disabled(!model.isRunning || model.isTransitioning || model.testerTaskActive || selectedPresets.isEmpty || model.testerURLs.isEmpty)

                if !model.isRunning {
                    Label("Start the engine on the main screen first.", systemImage: "exclamationmark.circle")
                        .font(.caption)
                        .foregroundStyle(.orange)
                }
                if !model.testerProgress.isEmpty {
                    Text(model.testerProgress)
                        .font(.caption)
                        .foregroundStyle(.secondary)
                }
            }
        }
    }

    private var resultsSection: some View {
        Section("Results") {
            if model.testerResults.isEmpty {
                Text("No results yet.")
                    .font(.footnote)
                    .foregroundStyle(.secondary)
            } else {
                ForEach(model.testerResults) { result in
                    ResultRow(
                        result: result,
                        isActivePreset: model.selectedPreset == result.preset,
                        onUsePreset: {
                            model.applyPreset(result.preset)
                            Haptics.notify(.success)
                        }
                    )
                }
            }
        }
    }

    private var exportSection: some View {
        Section {
            ShareLink(item: model.testerResultsText) {
                Label("Share results", systemImage: "square.and.arrow.up")
            }
            .disabled(model.testerResults.isEmpty)

            Button {
                UIPasteboard.general.string = model.testerResultsText
                Haptics.impact(.light)
                copiedResults = true
                Task { @MainActor in
                    try? await Task.sleep(nanoseconds: 1_500_000_000)
                    copiedResults = false
                }
            } label: {
                Label(
                    copiedResults ? String(localized: "Copied results") : String(localized: "Copy results"),
                    systemImage: copiedResults ? "checkmark.circle.fill" : "doc.on.doc"
                )
                .foregroundStyle(copiedResults ? Color.green : Color.accentColor)
            }
            .disabled(model.testerResults.isEmpty)
        }
    }

    private var orderedSelection: [Preset] {
        Preset.allCases.filter { selectedPresets.contains($0) }
    }

    private func addURL() {
        let error = model.addTesterURL(newURLText)
        urlValidationError = error
        if error == nil {
            newURLText = ""
            Haptics.impact(.light)
        } else {
            Haptics.notify(.error)
        }
    }

    private func binding(for preset: Preset) -> Binding<Bool> {
        Binding(
            get: { selectedPresets.contains(preset) },
            set: { isOn in
                Haptics.selection()
                if isOn {
                    selectedPresets.insert(preset)
                } else {
                    selectedPresets.remove(preset)
                }
            }
        )
    }
}

private struct ResultRow: View {
    let result: TestResult
    let isActivePreset: Bool
    let onUsePreset: () -> Void

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack(alignment: .top, spacing: 10) {
                StatusBadge(passed: result.passed)

                VStack(alignment: .leading, spacing: 3) {
                    Text(result.presetName)
                        .font(.subheadline.weight(.semibold))
                        .foregroundStyle(.primary)

                    Text(result.url)
                        .font(.caption)
                        .foregroundStyle(.secondary)
                        .lineLimit(1)
                        .truncationMode(.middle)

                    if !result.passed {
                        Text(result.errorText)
                            .font(.caption2)
                            .foregroundStyle(.red)
                    } else if !result.detail.isEmpty {
                        Text(result.detail)
                            .font(.caption2)
                            .foregroundStyle(.secondary)
                    }
                }

                Spacer(minLength: 8)

                Text("\(result.latencyMs) ms")
                    .font(.system(.caption, design: .monospaced))
                    .monospacedDigit()
                    .foregroundStyle(.secondary)
            }

            if result.passed {
                HStack {
                    Spacer()
                    if isActivePreset {
                        Label("Active", systemImage: "checkmark.circle.fill")
                            .font(.caption.weight(.semibold))
                            .foregroundStyle(.green)
                    } else {
                        Button("Use Preset") {
                            onUsePreset()
                        }
                        .buttonStyle(.bordered)
                        .controlSize(.small)
                    }
                }
            }
        }
        .padding(.vertical, 2)
    }
}

private struct StatusBadge: View {
    let passed: Bool

    var body: some View {
        Text(passed ? "PASS" : "FAIL")
            .font(.caption2.bold())
            .foregroundStyle(passed ? Color.green : Color.red)
            .padding(.horizontal, 7)
            .padding(.vertical, 3)
            .background(
                Capsule()
                    .fill((passed ? Color.green : Color.red).opacity(0.14))
            )
            .accessibilityLabel(passed ? "Passed" : "Failed")
    }
}
