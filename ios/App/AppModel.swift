import Combine
import Foundation
import SwiftUI

/// Mirrors `dpi_preset_t` from the C header. Raw values are part of the
/// locked contract and must not be reordered.
enum Preset: Int, CaseIterable, Identifiable, Sendable {
    case none = 0
    case tlsRecordSplit = 1
    case tlsTcpSplit = 2
    case ttlDisorderFast = 3
    case aggressive = 4
    case custom = 5

    var id: Int { rawValue }

    /// Localized preset names. The literals must match `dpi_preset_name()`
    /// in engine.c exactly (validate-ios.py checks both); the C strings
    /// stay the fallback reference.
    var displayName: String {
        switch self {
        case .none:
            return String(localized: "None")
        case .tlsRecordSplit:
            return String(localized: "TLS Record Split")
        case .tlsTcpSplit:
            return String(localized: "TLS + TCP Split")
        case .ttlDisorderFast:
            return String(localized: "TTL Disorder + Fast Retransmit")
        case .aggressive:
            return String(localized: "Aggressive")
        case .custom:
            return String(localized: "Custom")
        }
    }
}

/// Isolated log store so incoming engine logs only re-render the log console
/// section instead of invalidating the entire main dashboard Form.
@MainActor
final class LogStore: ObservableObject {
    @Published private(set) var entries: [LogEntry] = []

    private var currentGeneration: UInt64 = 0
    private let maxEntries = 500

    func syncSnapshot(_ snapshot: [LogEntry], generation: UInt64) {
        currentGeneration = generation
        if snapshot.count > maxEntries {
            entries = Array(snapshot.suffix(maxEntries))
        } else {
            entries = snapshot
        }
    }

    func appendBatch(_ batch: [LogEntry], generation: UInt64) {
        guard generation == currentGeneration, !batch.isEmpty else { return }
        entries.append(contentsOf: batch)
        if entries.count > maxEntries {
            entries.removeFirst(entries.count - maxEntries)
        }
    }

    func clear(newGeneration: UInt64) {
        currentGeneration = newGeneration
        entries.removeAll(keepingCapacity: false)
    }

    var joinedText: String {
        entries.map(\.formattedLine).joined(separator: "\n")
    }
}

/// Observable application state. All mutation happens on the main thread;
/// the C engine is only touched through `CoreBridge`.
@MainActor
final class AppModel: ObservableObject {
    // MARK: - Engine state

    @Published var isRunning = false
    @Published var isTransitioning = false
    @Published var statusText = String(localized: "Stopped")
    /// True after a failed start/stop/restart/update. Drives the failure
    /// banner and status dot without matching English substrings against
    /// localized status text.
    @Published private(set) var hasStatusError = false

    /// Listener ports. Persisted via UserDefaults; validated to 1024–65535 and distinct.
    @Published var httpPort: UInt16 = 8080 {
        didSet { if !isLoadingDefaults { savePortsToDefaults() } }
    }
    @Published var socksPort: UInt16 = 10808 {
        didSet { if !isLoadingDefaults { savePortsToDefaults() } }
    }
    @Published var pacPort: UInt16 = 8081 {
        didSet { if !isLoadingDefaults { savePortsToDefaults() } }
    }
    @Published private(set) var stats = dpi_stats_t()
    /// Whole seconds since the engine started, refreshed by the stats poller.
    @Published private(set) var uptimeSeconds: Int = 0
    @Published var selectedPreset: Preset = .tlsTcpSplit

    let logStore = LogStore()

    var logs: [LogEntry] {
        logStore.entries
    }

    /// Guards UserDefaults writes during initialization so loading persisted ports
    /// doesn't trigger `didSet` -> `savePortsToDefaults()` and overwrite other keys.
    private var isLoadingDefaults = false

    // MARK: - Tuning (mirrored from the C config)

    @Published var ttl: Int = 1
    @Published var ttlDelayMs: Int = 2
    @Published var chunkDelayMs: Int = 1
    @Published var tcpSplitCount: Int = 3
    @Published var tlsRecordCount: Int = 2
    @Published var splitOffset: Int = 0
    @Published var initialWaitMs: Int = 120
    @Published var padTarget: Int = 0
    @Published var padEnabled = false
    @Published var fastRetransmit = true
    @Published var httpHostMixCase = false
    @Published var httpHostMixSpace = false
    @Published var oobInject = false
    @Published var dnsProvider: DNSProvider = .system {
        didSet { if !isLoadingDefaults { saveDNSToDefaults() } }
    }
    @Published var customDNSServer = "" {
        didSet { if !isLoadingDefaults { saveDNSToDefaults() } }
    }
    @Published var pacBypass = ""
    @Published var verbose = false

    var dnsServer: String {
        switch dnsProvider {
        case .custom:
            if case .valid(let normalized, _, _) = DNSEndpointParser.validate(customDNSServer) {
                return normalized
            }
            return ""
        default:
            return dnsProvider.endpoint ?? ""
        }
    }

    var dnsSummaryText: String {
        if dnsProvider == .custom {
            let trimmed = customDNSServer.trimmingCharacters(in: .whitespacesAndNewlines)
            if trimmed.isEmpty {
                return String(localized: "Custom (not set)")
            }
            // An invalid stored value silently falls back to system DNS in
            // `dnsServer`; the summary must not claim it is active.
            if case .valid = DNSEndpointParser.validate(trimmed) {
                return String(localized: "Custom (\(trimmed))")
            }
            return String(localized: "Custom (invalid)")
        }
        return dnsProvider.displayName
    }

    // MARK: - Background keep-alive

    @Published var keepAliveEnabled = false {
        didSet {
            guard oldValue != keepAliveEnabled else { return }
            if keepAliveEnabled {
                // Only run the audio session while the engine is running;
                // toggling on while stopped takes effect at engine start.
                if isRunning && !isTransitioning {
                    startKeepAlive()
                }
            } else {
                stopKeepAlive()
            }
        }
    }
    @Published var keepAliveActive = false
    @Published var keepAliveError: String?

    // MARK: - Strategy tester

    @Published var testerURLs: [String] = ["https://example.com"]
    @Published private(set) var testerResults: [TestResult] = []
    @Published private(set) var isTesting = false
    @Published private(set) var testerProgress = ""
    @Published private(set) var testerCompletedCount = 0
    @Published private(set) var testerTotalCount = 0

    // MARK: - Private

    private let keepAlive = BackgroundKeepAlive()
    private var keepAliveCancellables: Set<AnyCancellable> = []
    private var pollTask: Task<Void, Never>?
    private var testerTask: Task<Void, Never>?
    /// True from run start until the tester task actually unwinds (its
    /// final block). Cancellation clears UI state immediately, but a new
    /// run must not overlap a still-probing cancelled task. Published so
    /// the Run button can disable itself during the unwind window.
    @Published private(set) var testerTaskActive = false
    private var activeTestID: UUID?
    private var restoreConfigAfterTest: dpi_config_t?
    private var isSceneBackgrounded = false
    private var strategyFlags: UInt32 = 0

    /// Mirrors `dpi_strategy_t` from the locked C header. The engine only acts
    /// on the flag bitmask, so every optional toggle must update both the
    /// tuning field and its bit here.
    private enum StrategyFlag {
        static let tlsRecordSplit: UInt32 = 1 << 0
        static let tcpSplit: UInt32 = 1 << 1
        static let ttlDisorder: UInt32 = 1 << 2
        static let httpHostMix: UInt32 = 1 << 3
        static let tlsPad: UInt32 = 1 << 4
        static let oob: UInt32 = 1 << 5
    }

    private enum DefaultsKey {
        static let httpPort = "httpPort"
        static let socksPort = "socksPort"
        static let pacPort = "pacPort"
        static let testerURLs = "testerURLs"
        static let dnsProvider = "dnsProvider"
        static let customDNSServer = "customDNSServer"
    }

    private static func setFlag(_ flags: UInt32, _ bit: UInt32, _ on: Bool) -> UInt32 {
        on ? (flags | bit) : (flags & ~bit)
    }

    init() {
        // Load persisted ports from UserDefaults, or use defaults if unset/invalid.
        loadPortsFromDefaults()
        // Validate and correct if needed (e.g., first launch with invalid stored values).
        validatePorts()
        loadDNSFromDefaults()
        loadTesterURLsFromDefaults()

        let snapshot = CoreBridge.shared.attachLogHandler { [weak self] batch, generation in
            self?.logStore.appendBatch(batch, generation: generation)
        }
        logStore.syncSnapshot(snapshot.entries, generation: snapshot.generation)

        configurePreset(.tlsTcpSplit)
        statusText = String(localized: "Stopped")

        // Propagate every keep-alive state change (including audio-session
        // interruptions handled inside BackgroundKeepAlive) back to the UI
        // state, on the main actor.
        keepAlive.$isActive
            .sink { [weak self] value in
                Task { @MainActor [weak self] in
                    self?.keepAliveActive = value
                }
            }
            .store(in: &keepAliveCancellables)
        keepAlive.$errorText
            .sink { [weak self] value in
                Task { @MainActor [weak self] in
                    self?.keepAliveError = value
                }
            }
            .store(in: &keepAliveCancellables)
    }

    deinit {
        pollTask?.cancel()
        testerTask?.cancel()
    }

    // MARK: - Persistence

    private static func readPort(from defaults: UserDefaults, key: String, fallback: UInt16) -> UInt16 {
        if let port = defaults.object(forKey: key) as? UInt16, (1024...65535).contains(port) {
            return port
        }
        if let port = defaults.object(forKey: key) as? Int, (1024...65535).contains(port) {
            return UInt16(port)
        }
        return fallback
    }

    /// Load ports from UserDefaults. If unset or invalid, fall back to defaults.
    private func loadPortsFromDefaults() {
        isLoadingDefaults = true
        defer { isLoadingDefaults = false }

        let defaults = UserDefaults.standard
        httpPort = Self.readPort(from: defaults, key: DefaultsKey.httpPort, fallback: 8080)
        socksPort = Self.readPort(from: defaults, key: DefaultsKey.socksPort, fallback: 10808)
        pacPort = Self.readPort(from: defaults, key: DefaultsKey.pacPort, fallback: 8081)
    }

    /// Save ports to UserDefaults.
    private func savePortsToDefaults() {
        let defaults = UserDefaults.standard
        defaults.set(Int(httpPort), forKey: DefaultsKey.httpPort)
        defaults.set(Int(socksPort), forKey: DefaultsKey.socksPort)
        defaults.set(Int(pacPort), forKey: DefaultsKey.pacPort)
    }

    /// Ensure ports are in valid range and distinct. Corrects and persists if needed.
    private func validatePorts() {
        isLoadingDefaults = true
        var changed = false

        if httpPort < 1024 || httpPort > 65535 {
            httpPort = 8080
            changed = true
        }
        if socksPort < 1024 || socksPort > 65535 {
            socksPort = 10808
            changed = true
        }
        if pacPort < 1024 || pacPort > 65535 {
            pacPort = 8081
            changed = true
        }

        if Set([httpPort, socksPort, pacPort]).count != 3 {
            httpPort = 8080
            socksPort = 10808
            pacPort = 8081
            changed = true
        }
        isLoadingDefaults = false

        let defaults = UserDefaults.standard
        if changed ||
            defaults.object(forKey: DefaultsKey.httpPort) == nil ||
            defaults.object(forKey: DefaultsKey.socksPort) == nil ||
            defaults.object(forKey: DefaultsKey.pacPort) == nil {
            savePortsToDefaults()
        }
    }

    private func loadTesterURLsFromDefaults() {
        if let saved = UserDefaults.standard.stringArray(forKey: DefaultsKey.testerURLs) {
            let cleaned = saved
                .map { $0.trimmingCharacters(in: .whitespacesAndNewlines) }
                .filter { !$0.isEmpty }
            if !cleaned.isEmpty {
                testerURLs = cleaned
                return
            }
        }
        testerURLs = ["https://example.com"]
    }

    private func saveTesterURLsToDefaults() {
        UserDefaults.standard.set(testerURLs, forKey: DefaultsKey.testerURLs)
    }

    private func loadDNSFromDefaults() {
        isLoadingDefaults = true
        defer { isLoadingDefaults = false }

        let defaults = UserDefaults.standard
        let savedCustom = (defaults.string(forKey: DefaultsKey.customDNSServer) ?? "")
            .trimmingCharacters(in: .whitespacesAndNewlines)
        if case .valid(let normalized, _, _) = DNSEndpointParser.validate(savedCustom) {
            customDNSServer = normalized
        } else {
            customDNSServer = ""
        }

        if let rawProvider = defaults.string(forKey: DefaultsKey.dnsProvider),
           let parsedProvider = DNSProvider(rawValue: rawProvider) {
            if parsedProvider == .custom && customDNSServer.isEmpty {
                dnsProvider = .system
                if !savedCustom.isEmpty {
                    CoreBridge.shared.note(
                        "Stored custom DNS was invalid; using System Default DNS instead"
                    )
                }
            } else {
                dnsProvider = parsedProvider
            }
        } else {
            dnsProvider = .system
        }
    }

    private func saveDNSToDefaults() {
        let defaults = UserDefaults.standard
        defaults.set(dnsProvider.rawValue, forKey: DefaultsKey.dnsProvider)
        defaults.set(customDNSServer, forKey: DefaultsKey.customDNSServer)
    }

    // MARK: - Derived UI values

    var versionText: String {
        let info = Bundle.main.infoDictionary
        let version = info?["CFBundleShortVersionString"] as? String ?? "1.0.0"
        let build = info?["CFBundleVersion"] as? String ?? "1"
        return "v\(version) (\(build))"
    }

    var pacURL: String {
        "http://127.0.0.1:\(pacPort)/proxy.pac"
    }

    var testerResultsText: String {
        var lines = [
            "iosdpi strategy tester",
            "dns: \(dnsSummaryText)",
            "preset\turl\tresult\tlatency_ms\terror"
        ]
        for result in testerResults {
            let status = result.passed ? "PASS" : "FAIL"
            lines.append("\(result.presetName)\t\(result.url)\t\(status)\t\(result.latencyMs)\t\(result.errorText)")
        }
        return lines.joined(separator: "\n")
    }

    // MARK: - Scene lifecycle

    func handleScenePhase(_ phase: ScenePhase) {
        switch phase {
        case .background:
            isSceneBackgrounded = true
            stopPolling()
        case .active:
            isSceneBackgrounded = false
            if isRunning && !isTransitioning {
                startPolling()
            }
        case .inactive:
            break
        @unknown default:
            break
        }
    }

    // MARK: - Start / stop

    func start() {
        guard !isRunning, !isTransitioning else { return }
        isTransitioning = true
        hasStatusError = false
        statusText = String(localized: "Starting…")
        let config = buildConfig()

        Task { @MainActor [weak self] in
            guard let self else { return }
            let rc = await CoreBridge.shared.startAsync(config: config)
            self.isTransitioning = false
            if rc == 0 {
                self.isRunning = true
                self.hasStatusError = false
                self.statusText = String(localized: "Running")
                self.refreshPorts()
                self.pushConfigIfDiverged(from: config)
                if !self.isSceneBackgrounded {
                    self.startPolling()
                }
                CoreBridge.shared.note(
                    "Engine started on 127.0.0.1 — HTTP \(self.httpPort), SOCKS5 \(self.socksPort), PAC \(self.pacPort) · DNS: \(self.dnsSummaryText)"
                )
                if self.keepAliveEnabled && !self.keepAliveActive {
                    self.startKeepAlive()
                }
                Haptics.notify(.success)
            } else {
                self.isRunning = false
                self.hasStatusError = true
                self.statusText = String(localized: "Start failed: \(Self.errnoText(rc))")
                CoreBridge.shared.note("Engine start failed: \(Self.errnoText(rc))")
                Haptics.notify(.error)
            }
        }
    }

    func stop() {
        guard isRunning, !isTransitioning else { return }
        cancelTesterForStateChange()
        isTransitioning = true
        hasStatusError = false
        statusText = String(localized: "Stopping…")
        stopPolling()

        Task { @MainActor [weak self] in
            guard let self else { return }
            let rc = await CoreBridge.shared.stopAsync()
            self.isTransitioning = false
            self.isRunning = false
            self.resetStatsIfNeeded()
            self.stopKeepAlive()
            if rc == 0 {
                self.hasStatusError = false
                self.statusText = String(localized: "Stopped")
                CoreBridge.shared.note("Engine stopped")
                Haptics.impact(.light)
            } else {
                self.hasStatusError = true
                self.statusText = String(localized: "Stop returned \(Self.errnoText(rc))")
                Haptics.notify(.error)
            }
        }
    }

    /// Stop + start so listener-port and DNS server changes take effect.
    func restartForConfigChange() {
        guard isRunning else {
            hasStatusError = false
            statusText = String(localized: "Configuration saved")
            return
        }
        guard !isTransitioning else { return }

        cancelTesterForStateChange()
        isTransitioning = true
        hasStatusError = false
        statusText = String(localized: "Restarting…")
        stopPolling()
        let config = buildConfig()

        Task { @MainActor [weak self] in
            guard let self else { return }
            let rc = await CoreBridge.shared.restartAsync(config: config)
            self.isTransitioning = false
            if rc == 0 {
                self.isRunning = true
                self.hasStatusError = false
                self.statusText = String(localized: "Running")
                self.refreshPorts()
                // Preset/DNS edits made during the restart were not pushed
                // (transitions suppress live updates); catch up now, same
                // as the start path.
                self.pushConfigIfDiverged(from: config)
                if !self.isSceneBackgrounded {
                    self.startPolling()
                }
                CoreBridge.shared.note("Engine restarted with the new configuration")
                if self.keepAliveEnabled && !self.keepAliveActive {
                    self.startKeepAlive()
                }
                Haptics.notify(.success)
            } else {
                self.isRunning = false
                self.hasStatusError = true
                self.resetStatsIfNeeded()
                self.stopKeepAlive()
                self.statusText = String(localized: "Restart failed: \(Self.errnoText(rc))")
                CoreBridge.shared.note("Engine restart failed: \(Self.errnoText(rc))")
                Haptics.notify(.error)
            }
        }
    }

    // MARK: - Presets and config

    func applyPreset(_ preset: Preset) {
        // Explicit preset choice supersedes any in-flight strategy tester restore.
        cancelTesterForStateChange()
        configurePreset(preset)
        if isRunning && !isTransitioning {
            pushLiveConfig()
        }
    }

    private func configurePreset(_ preset: Preset) {
        if preset == .custom {
            selectedPreset = .custom
            return
        }
        var cfg = CoreBridge.shared.makeDefaultConfig()
        _ = CoreBridge.shared.applyPreset(rawValue: preset.rawValue, to: &cfg)
        mirror(cfg)
        selectedPreset = preset
    }

    /// Called by CustomTuningView after its draft values were copied back.
    func commitCustomTuning() {
        cancelTesterForStateChange()
        selectedPreset = .custom
        restartForConfigChange()
    }

    // MARK: - Shareable config export / import

    /// Effective strategy bits that have no Custom tuning toggle. Derived
    /// from the built config so a shared config reproduces the exact flags
    /// the engine would run with right now.
    func strategyBitsForSharing() -> (tlsRecordSplit: Bool, tcpSplit: Bool, ttlDisorder: Bool) {
        let flags = buildConfig().flags
        return (
            (flags & StrategyFlag.tlsRecordSplit) != 0,
            (flags & StrategyFlag.tcpSplit) != 0,
            (flags & StrategyFlag.ttlDisorder) != 0
        )
    }

    /// Snapshot of the currently saved tuning values as a shareable config.
    func makeShareableConfig() -> ShareableConfig {
        let bits = strategyBitsForSharing()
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
            httpPort: Int(httpPort),
            socksPort: Int(socksPort),
            pacPort: Int(pacPort)
        )
    }

    /// Parses and fully validates pasted text (share link or JSON) using the
    /// app DNS validator. The failure case carries a user-facing message and
    /// state is never mutated.
    func parseShareableConfig(_ raw: String) -> Result<ShareableConfig, ShareableConfigError> {
        do {
            let config = try ShareableConfig.decode(raw) { candidate in
                DNSEndpointParser.validate(candidate).errorMessage
            }
            return .success(config)
        } catch let error as ShareableConfigError {
            return .failure(error)
        } catch {
            return .failure(.malformedData)
        }
    }

    /// Applies a validated shareable config through the same commit path as
    /// saving Custom tuning (preset becomes Custom; the engine restarts when
    /// running so listener ports and DNS take effect). Returns a user-facing
    /// error string, or nil on success.
    @discardableResult
    func applyShareableConfig(_ config: ShareableConfig) -> String? {
        let validated: ShareableConfig
        do {
            validated = try config.validated { candidate in
                DNSEndpointParser.validate(candidate).errorMessage
            }
        } catch let error as ShareableConfigError {
            return error.userMessage
        } catch {
            return String(localized: "This configuration could not be read. Paste a share link or JSON exported from iosdpi.")
        }

        ttl = validated.ttl
        ttlDelayMs = validated.ttlDelayMs
        chunkDelayMs = validated.chunkDelayMs
        tcpSplitCount = validated.tcpSplitCount
        tlsRecordCount = validated.tlsRecordCount
        splitOffset = validated.splitOffset
        initialWaitMs = validated.initialWaitMs
        padTarget = validated.padTarget
        padEnabled = validated.padEnabled
        fastRetransmit = validated.fastRetransmit
        httpHostMixCase = validated.httpHostMixCase
        httpHostMixSpace = validated.httpHostMixSpace
        oobInject = validated.oobInject
        verbose = validated.verbose

        var flags: UInt32 = 0
        flags = Self.setFlag(flags, StrategyFlag.tlsRecordSplit, validated.tlsRecordSplit)
        flags = Self.setFlag(flags, StrategyFlag.tcpSplit, validated.tcpSplit)
        flags = Self.setFlag(flags, StrategyFlag.ttlDisorder, validated.ttlDisorder)
        flags = Self.setFlag(flags, StrategyFlag.httpHostMix, validated.httpHostMixCase || validated.httpHostMixSpace)
        flags = Self.setFlag(flags, StrategyFlag.tlsPad, validated.padEnabled)
        flags = Self.setFlag(flags, StrategyFlag.oob, validated.oobInject)
        strategyFlags = flags

        if validated.dnsProvider == DNSProvider.custom.rawValue,
           case .valid(let normalized, _, _) = DNSEndpointParser.validate(validated.customDNSServer) {
            customDNSServer = normalized
        } else if validated.dnsProvider != DNSProvider.custom.rawValue {
            customDNSServer = validated.customDNSServer
        }
        dnsProvider = DNSProvider(rawValue: validated.dnsProvider) ?? .system
        pacBypass = validated.pacBypass
        httpPort = UInt16(validated.httpPort)
        socksPort = UInt16(validated.socksPort)
        pacPort = UInt16(validated.pacPort)

        commitCustomTuning()
        return nil
    }

    // MARK: - DNS settings

    func selectDNSProvider(_ provider: DNSProvider) {
        if provider == .custom {
            guard case .valid(let normalized, _, _) = DNSEndpointParser.validate(customDNSServer) else {
                return
            }
            if dnsProvider == .custom && customDNSServer == normalized {
                return
            }
            dnsProvider = .custom
            applyLiveDNSUpdate(reason: "Custom (\(normalized))")
            return
        }

        guard dnsProvider != provider else { return }
        dnsProvider = provider
        let label = provider == .system ? provider.displayName : "\(provider.displayName) (\(dnsServer))"
        applyLiveDNSUpdate(reason: label)
    }

    @discardableResult
    func applyCustomDNS(_ raw: String) -> String? {
        switch DNSEndpointParser.validate(raw) {
        case .invalid(let message):
            return message
        case .valid(let normalized, _, _):
            isLoadingDefaults = true
            customDNSServer = normalized
            dnsProvider = .custom
            isLoadingDefaults = false
            saveDNSToDefaults()
            applyLiveDNSUpdate(reason: "Custom (\(normalized))")
            return nil
        }
    }

    private func applyLiveDNSUpdate(reason: String) {
        // A DNS switch supersedes any in-flight tester run: the tester
        // would otherwise overwrite this change with its snapshot DNS.
        cancelTesterForStateChange()
        if isRunning && !isTransitioning {
            let rc = pushLiveConfig()
            if rc == 0 {
                CoreBridge.shared.note("DNS set to \(reason); cache flushed")
            } else {
                CoreBridge.shared.note(
                    "DNS set to \(reason), but the live update failed: \(Self.errnoText(rc))"
                )
            }
        } else {
            CoreBridge.shared.note("DNS set to \(reason)")
        }
    }

    /// Builds the complete C config from the preset plus every published
    /// tuning value. Listener ports are included; the core ignores them while
    /// running, which is why port changes go through restartForConfigChange().
    func buildConfig() -> dpi_config_t {
        var cfg = CoreBridge.shared.makeDefaultConfig()

        if selectedPreset == .custom {
            cfg.flags = strategyFlags
        } else {
            _ = CoreBridge.shared.applyPreset(rawValue: selectedPreset.rawValue, to: &cfg)
        }

        cfg.preset = Int32(selectedPreset.rawValue)
        // Optional toggles are authoritative: sync the flag bitmask with the
        // tuning fields or the engine will silently ignore them.
        cfg.flags = Self.setFlag(cfg.flags, StrategyFlag.tlsPad, padEnabled)
        cfg.flags = Self.setFlag(cfg.flags, StrategyFlag.httpHostMix,
                                httpHostMixCase || httpHostMixSpace)
        cfg.flags = Self.setFlag(cfg.flags, StrategyFlag.oob, oobInject)
        cfg.enable_http = true
        cfg.enable_socks = true
        cfg.enable_pac = true
        cfg.http_port = httpPort
        cfg.socks_port = socksPort
        cfg.pac_port = pacPort

        cfg.ttl = UInt8(clamping: ttl)
        cfg.ttl_delay_ms = UInt16(clamping: ttlDelayMs)
        cfg.chunk_delay_ms = UInt16(clamping: chunkDelayMs)
        cfg.tcp_split_count = UInt8(clamping: tcpSplitCount)
        cfg.tls_record_count = UInt8(clamping: tlsRecordCount)
        cfg.split_offset = UInt16(clamping: splitOffset)
        cfg.initial_wait_ms = UInt16(clamping: initialWaitMs)
        cfg.pad_target = UInt16(clamping: padTarget)
        cfg.pad_enable = padEnabled
        cfg.fast_retransmit_tail = fastRetransmit
        cfg.http_host_mix_case = httpHostMixCase
        cfg.http_host_mix_space = httpHostMixSpace
        cfg.oob_inject = oobInject
        cfg.verbose = verbose

        CoreBridge.shared.setBindAddr("127.0.0.1", in: &cfg)
        CoreBridge.shared.setDNSServer(dnsServer, in: &cfg)
        CoreBridge.shared.setPACBypass(pacBypass, in: &cfg)
        return cfg
    }

    private func mirror(_ cfg: dpi_config_t) {
        strategyFlags = cfg.flags
        ttl = Int(cfg.ttl)
        ttlDelayMs = Int(cfg.ttl_delay_ms)
        chunkDelayMs = Int(cfg.chunk_delay_ms)
        tcpSplitCount = min(max(Int(cfg.tcp_split_count), 2), 8)
        tlsRecordCount = Int(cfg.tls_record_count)
        splitOffset = Int(cfg.split_offset)
        initialWaitMs = Int(cfg.initial_wait_ms)
        padTarget = Int(cfg.pad_target)
        padEnabled = cfg.pad_enable || (cfg.flags & StrategyFlag.tlsPad) != 0
        fastRetransmit = cfg.fast_retransmit_tail
        httpHostMixCase = cfg.http_host_mix_case
        httpHostMixSpace = cfg.http_host_mix_space
        oobInject = cfg.oob_inject || (cfg.flags & StrategyFlag.oob) != 0
        verbose = cfg.verbose
        pacBypass = CoreBridge.shared.pacBypass(in: cfg)
    }

    /// After an async start/restart completes, push the current config if
    /// the user changed preset/DNS while the transition was in flight
    /// (those edits cannot push live during a transition).
    private func pushConfigIfDiverged(from captured: dpi_config_t) {
        let current = buildConfig()
        if current.flags != captured.flags ||
           current.preset != captured.preset ||
           CoreBridge.shared.dnsServer(in: current) !=
               CoreBridge.shared.dnsServer(in: captured) {
            pushLiveConfig()
        }
    }

    @discardableResult
    private func pushLiveConfig() -> Int32 {
        let rc = CoreBridge.shared.update(config: buildConfig())
        let wasError = hasStatusError
        hasStatusError = rc != 0
        if rc != 0 {
            statusText = String(localized: "Update failed: \(Self.errnoText(rc))")
        } else if wasError && isRunning {
            statusText = String(localized: "Running")
        }
        return rc
    }

    private func refreshPorts() {
        isLoadingDefaults = true
        defer { isLoadingDefaults = false }
        let http = CoreBridge.shared.httpPort
        let socks = CoreBridge.shared.socksPort
        let pac = CoreBridge.shared.pacPort
        if http != 0 { httpPort = http }
        if socks != 0 { socksPort = socks }
        if pac != 0 { pacPort = pac }
    }

    // MARK: - Stats polling

    private func startPolling() {
        stopPolling()
        refreshStats()
        pollTask = Task { @MainActor [weak self] in
            while !Task.isCancelled {
                try? await Task.sleep(nanoseconds: 1_000_000_000)
                guard !Task.isCancelled, let self else { break }
                self.updateUptime()
                self.refreshStats()
            }
        }
    }

    private func stopPolling() {
        pollTask?.cancel()
        pollTask = nil
    }

    private func refreshStats() {
        guard isRunning, !isTransitioning else { return }
        guard let latest = CoreBridge.shared.statsIfAvailable() else { return }
        guard !Self.statsEqual(stats, latest) else { return }
        stats = latest
        updateUptime()
    }

    /// Derives uptime from the engine's Unix start stamp.
    private func updateUptime() {
        guard isRunning, stats.start_unix > 0 else {
            if uptimeSeconds != 0 { uptimeSeconds = 0 }
            return
        }
        let seconds = max(0, Int(Date().timeIntervalSince1970) - Int(stats.start_unix))
        if uptimeSeconds != seconds { uptimeSeconds = seconds }
    }

    private func resetStatsIfNeeded() {
        let zero = dpi_stats_t()
        if !Self.statsEqual(stats, zero) {
            stats = zero
        }
        if uptimeSeconds != 0 { uptimeSeconds = 0 }
    }

    private static func statsEqual(_ lhs: dpi_stats_t, _ rhs: dpi_stats_t) -> Bool {
        lhs.connections_total == rhs.connections_total &&
        lhs.connections_active == rhs.connections_active &&
        lhs.connections_failed == rhs.connections_failed &&
        lhs.bytes_up == rhs.bytes_up &&
        lhs.bytes_down == rhs.bytes_down &&
        lhs.desync_applied == rhs.desync_applied &&
        lhs.tls_sni_parsed == rhs.tls_sni_parsed &&
        lhs.tls_rec_split_applied == rhs.tls_rec_split_applied &&
        lhs.tcp_split_applied == rhs.tcp_split_applied &&
        lhs.ttl_disorder_applied == rhs.ttl_disorder_applied &&
        lhs.http_rewritten == rhs.http_rewritten &&
        lhs.dns_cache_hits == rhs.dns_cache_hits &&
        lhs.dns_cache_misses == rhs.dns_cache_misses &&
        lhs.dns_failures == rhs.dns_failures &&
        lhs.dns_queries == rhs.dns_queries &&
        lhs.timeouts == rhs.timeouts &&
        lhs.start_unix == rhs.start_unix
    }

    // MARK: - Logs

    func clearLogs() {
        let generation = CoreBridge.shared.clearLogs()
        logStore.clear(newGeneration: generation)
    }

    // MARK: - Keep-alive

    private func startKeepAlive() {
        keepAlive.start()
        keepAliveActive = keepAlive.isActive
        keepAliveError = keepAlive.errorText
    }

    private func stopKeepAlive() {
        keepAlive.stop()
        keepAliveActive = false
        keepAliveError = keepAlive.errorText
    }

    // MARK: - Strategy tester

    @discardableResult
    func addTesterURL(_ raw: String) -> String? {
        let trimmed = raw.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !trimmed.isEmpty else {
            return String(localized: "Enter a URL to add.")
        }
        let candidate = trimmed.contains("://") ? trimmed : "https://\(trimmed)"
        guard let components = URLComponents(string: candidate),
              let scheme = components.scheme?.lowercased(),
              scheme == "http" || scheme == "https",
              let host = components.host, !host.isEmpty else {
            return String(localized: "Enter a valid http:// or https:// URL.")
        }
        let canonical = components.string ?? candidate
        if testerURLs.contains(where: { $0.caseInsensitiveCompare(canonical) == .orderedSame }) {
            return String(localized: "URL is already in the list.")
        }
        testerURLs.append(canonical)
        saveTesterURLsToDefaults()
        return nil
    }

    func removeTesterURLs(at offsets: IndexSet) {
        guard !isTesting else { return }
        testerURLs.remove(atOffsets: offsets)
        saveTesterURLsToDefaults()
    }

    func removeTesterURL(_ url: String) {
        guard !isTesting else { return }
        testerURLs.removeAll { $0 == url }
        saveTesterURLsToDefaults()
    }

    func resetTesterURLs() {
        guard !isTesting else { return }
        testerURLs = ["https://example.com"]
        saveTesterURLsToDefaults()
    }

    /// Replace the tester URL list with a predefined region list
    /// (controls first, then blocked sites). Constants are pre-validated;
    /// assignment is atomic rather than per-URL adds.
    func replaceTesterURLs(with urls: [String]) {
        guard !isTesting else { return }
        var seen = Set<String>()
        testerURLs = urls.filter { seen.insert($0.lowercased()).inserted }
        saveTesterURLsToDefaults()
    }

    func runStrategyTests(urls: [String], presets: [Preset]) {
        guard isRunning, !isTransitioning else {
            statusText = String(localized: "Start the engine before running the tester")
            return
        }
        guard !isTesting, !testerTaskActive else { return }

        let cleaned = urls
            .map { $0.trimmingCharacters(in: .whitespacesAndNewlines) }
            .filter { !$0.isEmpty }
        let chosen = presets.isEmpty ? Preset.allCases : presets
        guard !cleaned.isEmpty, !chosen.isEmpty else { return }

        let testID = UUID()
        let snapshotConfig = buildConfig()
        activeTestID = testID
        restoreConfigAfterTest = snapshotConfig
        testerTaskActive = true
        isTesting = true
        testerResults = []
        testerCompletedCount = 0
        testerTotalCount = chosen.count * cleaned.count
        testerProgress = String(localized: "Starting…")

        let tester = StrategyTester(baseConfig: snapshotConfig)
        let proxyPort = httpPort

        testerTask = Task { @MainActor [weak self] in
            guard let self else { return }
            let results = await tester.run(
                urls: cleaned,
                presets: chosen,
                proxyPort: proxyPort,
                onProgress: { [weak self] completed, total, message in
                    guard let self, self.activeTestID == testID else { return }
                    self.testerCompletedCount = completed
                    self.testerTotalCount = total
                    self.testerProgress = String(localized: "\(completed)/\(total) · \(message)")
                },
                onResult: { [weak self] result in
                    guard let self, self.activeTestID == testID else { return }
                    self.testerResults.append(result)
                }
            )

            guard self.activeTestID == testID else {
                // Superseded/cancelled: release the overlap guard. A new
                // run cannot have started yet (it waits on this flag).
                self.testerTaskActive = false
                return
            }

            if let original = self.restoreConfigAfterTest, self.isRunning {
                let rc = CoreBridge.shared.update(config: original)
                if rc != 0 {
                    self.hasStatusError = true
                    self.statusText = String(localized: "Update failed: \(Self.errnoText(rc))")
                    CoreBridge.shared.note(
                        "Strategy tester: restoring your configuration failed: \(Self.errnoText(rc))"
                    )
                }
            }
            self.activeTestID = nil
            self.restoreConfigAfterTest = nil
            self.testerTaskActive = false
            self.testerTask = nil
            self.isTesting = false
            self.testerResults = results

            if Task.isCancelled {
                self.testerProgress = String(localized: "Stopped (\(results.count)/\(self.testerTotalCount) completed)")
            } else {
                let passed = results.filter(\.passed).count
                self.testerCompletedCount = self.testerTotalCount
                self.testerProgress = String(localized: "Finished: \(passed)/\(results.count) passed")
                Haptics.notify(passed > 0 ? .success : .warning)
            }
        }
    }

    func stopStrategyTests() {
        guard isTesting else { return }
        testerTask?.cancel()
        Haptics.impact(.light)
    }

    private func cancelTesterForStateChange() {
        activeTestID = nil
        restoreConfigAfterTest = nil
        if isTesting {
            testerTask?.cancel()
            testerTask = nil
            isTesting = false
            testerProgress = String(localized: "Stopped")
        }
    }

    // MARK: - Helpers

    /// Darwin errno values; Linux values are included because the same core
    /// also runs in the CI test harness.
    static func errnoText(_ code: Int32) -> String {
        switch Int(code) {
        case 0:
            return String(localized: "OK")
        case -48, -98:
            return String(localized: "port already in use (EADDRINUSE, \(code))")
        case -13:
            return String(localized: "permission denied (EACCES, \(code))")
        case -12:
            return String(localized: "out of memory (ENOMEM, \(code))")
        case -22:
            return String(localized: "invalid configuration (EINVAL, \(code))")
        case -9:
            return String(localized: "bad file descriptor (EBADF, \(code))")
        default:
            return String(localized: "error \(code)")
        }
    }
}
