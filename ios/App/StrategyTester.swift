import Combine
import Foundation
import SwiftUI
import UIKit

struct TestResult: Identifiable {
    let id = UUID()
    let presetName: String
    let url: String
    let passed: Bool
    let latencyMs: Int
    let errorText: String
    let detail: String
}

/// Runs each selected preset against each URL through the local proxy.
/// Requests are sequential so a failure cannot be blamed on concurrency.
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
             onProgress: @escaping (Int, Int, String) -> Void,
             onResult: ((TestResult) -> Void)? = nil) async -> [TestResult] {
        let original = baseConfig ?? CoreBridge.shared.currentConfig()
        let total = max(presets.count * urls.count, 1)
        var completed = 0
        var output: [TestResult] = []

        isRunning = true
        results = []

        for preset in presets {
            if Task.isCancelled { break }

            var cfg = baseConfig ?? CoreBridge.shared.makeDefaultConfig()
            _ = CoreBridge.shared.applyPreset(rawValue: preset.rawValue, to: &cfg)
            cfg.preset = Int32(preset.rawValue)
            let rc = CoreBridge.shared.update(config: cfg)
            if rc != 0 {
                onProgress(completed, total, "\(preset.displayName): config update failed (\(rc))")
            }

            // Give the engine a moment to pick up the new strategy.
            try? await Task.sleep(nanoseconds: 150_000_000)

            for url in urls {
                if Task.isCancelled { break }
                onProgress(completed, total, "\(preset.displayName) · \(url)")

                let probe = await Self.probe(urlString: url, proxyPort: proxyPort)
                let result = TestResult(
                    presetName: preset.displayName,
                    url: url,
                    passed: probe.passed,
                    latencyMs: probe.latencyMs,
                    errorText: probe.errorText,
                    detail: probe.detail
                )
                output.append(result)
                completed += 1
                onResult?(result)
                onProgress(completed, total, "\(preset.displayName) · \(url)")
            }
        }

        // Put the user's own strategy back, whatever happened above.
        if let original = original {
            _ = CoreBridge.shared.update(config: original)
        }

        results = output
        isRunning = false
        return output
    }

    // MARK: - One request

    private struct ProbeOutcome {
        let passed: Bool
        let latencyMs: Int
        let errorText: String
        let detail: String
    }

    private static func probe(urlString: String, proxyPort: UInt16) async -> ProbeOutcome {
        guard let url = URL(string: urlString),
              let scheme = url.scheme?.lowercased(),
              scheme == "http" || scheme == "https" else {
            return ProbeOutcome(passed: false, latencyMs: 0,
                                errorText: "Invalid URL (use http:// or https://)",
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
        configuration.timeoutIntervalForRequest = 12
        configuration.timeoutIntervalForResource = 20
        configuration.waitsForConnectivity = false
        configuration.requestCachePolicy = .reloadIgnoringLocalCacheData
        configuration.urlCache = nil

        let session = URLSession(configuration: configuration)
        defer { session.finishTasksAndInvalidate() }

        var request = URLRequest(url: url)
        request.httpMethod = "GET"
        request.cachePolicy = .reloadIgnoringLocalCacheData
        request.timeoutInterval = 12

        let started = Date()
        do {
            let (data, response) = try await session.data(for: request)
            let latency = Int(Date().timeIntervalSince(started) * 1000)
            let status = (response as? HTTPURLResponse)?.statusCode ?? 0
            let passed = (200..<400).contains(status)
            if passed {
                return ProbeOutcome(passed: true, latencyMs: latency,
                                    errorText: "",
                                    detail: "HTTP \(status) · \(data.count) bytes")
            }
            return ProbeOutcome(passed: false, latencyMs: latency,
                                errorText: "HTTP \(status)",
                                detail: "\(data.count) bytes")
        } catch {
            let latency = Int(Date().timeIntervalSince(started) * 1000)
            let nsError = error as NSError
            if nsError.domain == NSURLErrorDomain {
                let name = errorName(for: nsError.code)
                return ProbeOutcome(passed: false, latencyMs: latency,
                                    errorText: "\(name) (\(nsError.code)): \(nsError.localizedDescription)",
                                    detail: "")
            }
            return ProbeOutcome(passed: false, latencyMs: latency,
                                errorText: "\(nsError.domain) \(nsError.code): \(nsError.localizedDescription)",
                                detail: "")
        }
    }

    private static func errorName(for code: Int) -> String {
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

// MARK: - View

struct StrategyTesterView: View {
    @ObservedObject var model: AppModel

    @State private var urlsText = "https://example.com"
    @State private var selectedPresets: Set<Preset> = Set(Preset.allCases)

    var body: some View {
        Form {
            Section {
                TextEditor(text: $urlsText)
                    .font(.system(.footnote, design: .monospaced))
                    .frame(minHeight: 96)
                    .textInputAutocapitalization(.never)
                    .autocorrectionDisabled()
                    .keyboardType(.URL)
            } header: {
                Text("URLs")
            } footer: {
                Text("One URL per line. Only http:// and https:// are tested. Every request is sent through 127.0.0.1:\(model.httpPort).")
            }

            Section {
                ForEach(Preset.allCases) { preset in
                    Toggle(preset.displayName, isOn: binding(for: preset))
                }
                HStack {
                    Button("Select all") {
                        selectedPresets = Set(Preset.allCases)
                    }
                    Spacer()
                    Button("Select none") {
                        selectedPresets.removeAll()
                    }
                }
                .font(.footnote)
            } header: {
                Text("Presets")
            } footer: {
                Text("Custom tests the tuning saved in Custom Tuning. The original preset is restored when the run finishes.")
            }

            Section {
                Button {
                    model.runStrategyTests(urls: parsedURLs, presets: orderedSelection)
                } label: {
                    HStack {
                        Spacer()
                        Text(model.isTesting ? "Testing…" : "Run tests")
                        Spacer()
                    }
                }
                .disabled(model.isTesting || !model.isRunning || selectedPresets.isEmpty || parsedURLs.isEmpty)

                if !model.isRunning {
                    Text("Start the engine on the main screen first.")
                        .font(.caption)
                        .foregroundColor(.orange)
                }
                if !model.testerProgress.isEmpty {
                    Text(model.testerProgress)
                        .font(.caption)
                        .foregroundColor(.secondary)
                }
            }

            Section("Results") {
                if model.testerResults.isEmpty {
                    Text("No results yet.")
                        .font(.footnote)
                        .foregroundColor(.secondary)
                } else {
                    ForEach(model.testerResults) { result in
                        ResultRow(result: result)
                    }
                }
            }

            Section {
                ShareLink(item: model.testerResultsText) {
                    Label("Share results", systemImage: "square.and.arrow.up")
                }
                .disabled(model.testerResults.isEmpty)

                Button {
                    UIPasteboard.general.string = model.testerResultsText
                } label: {
                    Label("Copy results", systemImage: "doc.on.doc")
                }
                .disabled(model.testerResults.isEmpty)
            }
        }
        .navigationTitle("Strategy Tester")
        .navigationBarTitleDisplayMode(.inline)
    }

    private var parsedURLs: [String] {
        urlsText
            .split(whereSeparator: { $0.isNewline })
            .map { $0.trimmingCharacters(in: .whitespaces) }
            .filter { !$0.isEmpty }
    }

    private var orderedSelection: [Preset] {
        Preset.allCases.filter { selectedPresets.contains($0) }
    }

    private func binding(for preset: Preset) -> Binding<Bool> {
        Binding(
            get: { selectedPresets.contains(preset) },
            set: { isOn in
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

    var body: some View {
        HStack(alignment: .top, spacing: 8) {
            Image(systemName: result.passed ? "checkmark.circle.fill" : "xmark.circle.fill")
                .foregroundColor(result.passed ? .green : .red)
            VStack(alignment: .leading, spacing: 2) {
                Text(result.presetName)
                    .font(.subheadline.bold())
                Text(result.url)
                    .font(.caption)
                    .foregroundColor(.secondary)
                    .lineLimit(1)
                if !result.passed {
                    Text(result.errorText)
                        .font(.caption2)
                        .foregroundColor(.red)
                } else if !result.detail.isEmpty {
                    Text(result.detail)
                        .font(.caption2)
                        .foregroundColor(.secondary)
                }
            }
            Spacer()
            Text("\(result.latencyMs) ms")
                .font(.system(.caption, design: .monospaced))
                .foregroundColor(.secondary)
        }
    }
}
