import Combine
import Foundation

/// Mirrors `dpi_preset_t` from the C header. Raw values are part of the
/// locked contract and must not be reordered.
enum Preset: Int, CaseIterable, Identifiable {
    case none = 0
    case tlsRecordSplit = 1
    case tlsTcpSplit = 2
    case ttlDisorderFast = 3
    case aggressive = 4
    case custom = 5

    var id: Int { rawValue }

    /// Comes straight from `dpi_preset_name()` so the UI and the engine can
    /// never drift apart.
    var displayName: String {
        CoreBridge.shared.presetName(rawValue: rawValue)
    }
}

/// Observable application state. All mutation happens on the main thread;
/// the C engine is only touched through `CoreBridge`.
@MainActor
final class AppModel: ObservableObject {
    // MARK: - Engine state

    @Published var isRunning = false
    @Published var isTransitioning = false
    @Published var statusText = "Stopped"
    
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
    @Published var stats = dpi_stats_t()
    @Published var logs: [String] = []
    @Published var selectedPreset: Preset = .tlsTcpSplit
    
    /// Guards UserDefaults writes during initialization so loading persisted ports
    /// doesn't trigger `didSet` -> `savePortsToDefaults()` and overwrite other keys.
    private var isLoadingDefaults = false

    // MARK: - Tuning (mirrored from the C config)

    @Published var ttl: Int = 1
    @Published var ttlDelayMs: Int = 5
    @Published var chunkDelayMs: Int = 0
    @Published var tcpSplitCount: Int = 3
    @Published var tlsRecordCount: Int = 2
    @Published var splitOffset: Int = 0
    @Published var initialWaitMs: Int = 120
    @Published var padTarget: Int = 512
    @Published var padEnabled = false
    @Published var fastRetransmit = true
    @Published var httpHostMixCase = false
    @Published var httpHostMixSpace = false
    @Published var oobInject = false
    @Published var dnsServer = ""
    @Published var pacBypass = ""
    @Published var verbose = false

    // MARK: - Background keep-alive

    @Published var keepAliveEnabled = false {
        didSet {
            guard oldValue != keepAliveEnabled else { return }
            if keepAliveEnabled {
                startKeepAlive()
            } else {
                stopKeepAlive()
            }
        }
    }
    @Published var keepAliveActive = false
    @Published var keepAliveError: String?

    // MARK: - Strategy tester

    @Published var testerResults: [TestResult] = []
    @Published var isTesting = false
    @Published var testerProgress = ""

    // MARK: - Private

    private let keepAlive = BackgroundKeepAlive()
    private var pollTimer: Timer?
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

    private static func setFlag(_ flags: UInt32, _ bit: UInt32, _ on: Bool) -> UInt32 {
        on ? (flags | bit) : (flags & ~bit)
    }

    init() {
        // Load persisted ports from UserDefaults, or use defaults if unset/invalid.
        loadPortsFromDefaults()
        // Validate and correct if needed (e.g., first launch with invalid stored values).
        validatePorts()

        CoreBridge.shared.onLog = { [weak self] line in
            self?.appendLog(line)
        }

        applyPreset(.tlsTcpSplit)
        statusText = "Stopped"
    }
    
    /// Load ports from UserDefaults. If unset or invalid, fall back to defaults.
    private func loadPortsFromDefaults() {
        isLoadingDefaults = true
        defer { isLoadingDefaults = false }
        
        let defaults = UserDefaults.standard
        
        if let http = defaults.object(forKey: "httpPort") as? UInt16,
           http >= 1024 && http <= 65535 {
            httpPort = http
        } else {
            httpPort = 8080
        }
        
        if let socks = defaults.object(forKey: "socksPort") as? UInt16,
           socks >= 1024 && socks <= 65535 {
            socksPort = socks
        } else {
            socksPort = 10808
        }
        
        if let pac = defaults.object(forKey: "pacPort") as? UInt16,
           pac >= 1024 && pac <= 65535 {
            pacPort = pac
        } else {
            pacPort = 8081
        }
    }
    
    /// Save ports to UserDefaults.
    private func savePortsToDefaults() {
        let defaults = UserDefaults.standard
        defaults.set(httpPort, forKey: "httpPort")
        defaults.set(socksPort, forKey: "socksPort")
        defaults.set(pacPort, forKey: "pacPort")
    }
    
    /// Ensure ports are in valid range and distinct. Corrects and persists if needed.
    private func validatePorts() {
        // Clamp to valid range
        if httpPort < 1024 || httpPort > 65535 { httpPort = 8080 }
        if socksPort < 1024 || socksPort > 65535 { socksPort = 10808 }
        if pacPort < 1024 || pacPort > 65535 { pacPort = 8081 }
        
        // Ensure distinct; if collision, reassign to defaults
        let ports = [httpPort, socksPort, pacPort]
        if Set(ports).count != 3 {
            httpPort = 8080
            socksPort = 10808
            pacPort = 8081
        }
        // Persist corrected values
        savePortsToDefaults()
    }

    deinit {
        pollTimer?.invalidate()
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
            "preset\turl\tresult\tlatency_ms\terror"
        ]
        for result in testerResults {
            let status = result.passed ? "PASS" : "FAIL"
            lines.append("\(result.presetName)\t\(result.url)\t\(status)\t\(result.latencyMs)\t\(result.errorText)")
        }
        return lines.joined(separator: "\n")
    }

    // MARK: - Start / stop

    func start() {
        guard !isRunning, !isTransitioning else { return }
        isTransitioning = true
        statusText = "Starting…"

        let rc = CoreBridge.shared.start(config: buildConfig())
        if rc == 0 {
            isRunning = true
            statusText = "Running"
            refreshPorts()
            startPolling()
            CoreBridge.shared.note("Engine started on 127.0.0.1 — HTTP \(httpPort), SOCKS5 \(socksPort), PAC \(pacPort)")
            if keepAliveEnabled && !keepAliveActive {
                startKeepAlive()
            }
        } else {
            isRunning = false
            statusText = "Start failed: \(Self.errnoText(rc))"
            CoreBridge.shared.note("Engine start failed: \(Self.errnoText(rc))")
        }
        isTransitioning = false
    }

    func stop() {
        guard isRunning, !isTransitioning else { return }
        isTransitioning = true
        statusText = "Stopping…"

        let rc = CoreBridge.shared.stop()
        stopPolling()
        isRunning = false
        stats = dpi_stats_t()
        if keepAliveActive {
            keepAlive.stop()
            keepAliveActive = false
        }
        if rc == 0 {
            statusText = "Stopped"
            CoreBridge.shared.note("Engine stopped")
        } else {
            statusText = "Stop returned \(Self.errnoText(rc))"
        }
        isTransitioning = false
    }

    /// Stop + start so listener-port changes take effect.
    func restartForConfigChange() {
        guard isRunning else {
            statusText = "Configuration saved"
            return
        }
        isTransitioning = true
        statusText = "Restarting…"
        _ = CoreBridge.shared.stop()
        stopPolling()

        let rc = CoreBridge.shared.start(config: buildConfig())
        if rc == 0 {
            isRunning = true
            statusText = "Running"
            refreshPorts()
            startPolling()
            CoreBridge.shared.note("Engine restarted with the new configuration")
        } else {
            isRunning = false
            statusText = "Restart failed: \(Self.errnoText(rc))"
            CoreBridge.shared.note("Engine restart failed: \(Self.errnoText(rc))")
        }
        isTransitioning = false
    }

    // MARK: - Presets and config

    func applyPreset(_ preset: Preset) {
        if preset == .custom {
            selectedPreset = .custom
            return
        }
        var cfg = CoreBridge.shared.makeDefaultConfig()
        _ = CoreBridge.shared.applyPreset(rawValue: preset.rawValue, to: &cfg)
        mirror(cfg)
        selectedPreset = preset
        if isRunning {
            pushLiveConfig()
        }
    }

    /// Called by CustomTuningView after its draft values were copied back.
    func commitCustomTuning() {
        selectedPreset = .custom
        restartForConfigChange()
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
        tcpSplitCount = Int(cfg.tcp_split_count)
        tlsRecordCount = Int(cfg.tls_record_count)
        splitOffset = Int(cfg.split_offset)
        initialWaitMs = Int(cfg.initial_wait_ms)
        padTarget = Int(cfg.pad_target)
        padEnabled = cfg.pad_enable
        fastRetransmit = cfg.fast_retransmit_tail
        httpHostMixCase = cfg.http_host_mix_case
        httpHostMixSpace = cfg.http_host_mix_space
        oobInject = cfg.oob_inject
        verbose = cfg.verbose
        dnsServer = CoreBridge.shared.dnsServer(in: cfg)
        pacBypass = CoreBridge.shared.pacBypass(in: cfg)
    }

    private func pushLiveConfig() {
        let rc = CoreBridge.shared.update(config: buildConfig())
        if rc != 0 {
            statusText = "Update failed: \(Self.errnoText(rc))"
        }
    }

    private func refreshPorts() {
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
        let timer = Timer(timeInterval: 1.0, repeats: true) { [weak self] _ in
            Task { @MainActor [weak self] in
                self?.refreshStats()
            }
        }
        RunLoop.main.add(timer, forMode: .common)
        pollTimer = timer
        Task { @MainActor [weak self] in
            self?.refreshStats()
        }
    }

    private func stopPolling() {
        pollTimer?.invalidate()
        pollTimer = nil
    }

    private func refreshStats() {
        guard isRunning else { return }
        stats = CoreBridge.shared.stats()
    }

    // MARK: - Logs

    func clearLogs() {
        logs.removeAll()
        CoreBridge.shared.clearLogs()
    }

    private func appendLog(_ line: String) {
        logs.append(line)
        if logs.count > 500 {
            logs.removeFirst(logs.count - 500)
        }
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

    func runStrategyTests(urls: [String], presets: [Preset]) {
        guard isRunning else {
            statusText = "Start the engine before running the tester"
            return
        }
        guard !isTesting else { return }

        let cleaned = urls
            .map { $0.trimmingCharacters(in: .whitespacesAndNewlines) }
            .filter { !$0.isEmpty }
        let chosen = presets.isEmpty ? Preset.allCases : presets
        guard !cleaned.isEmpty, !chosen.isEmpty else { return }

        isTesting = true
        testerResults = []
        testerProgress = "Starting…"

        let tester = StrategyTester(baseConfig: buildConfig())
        let proxyPort = httpPort

        Task {
            let results = await tester.run(
                urls: cleaned,
                presets: chosen,
                proxyPort: proxyPort,
                onProgress: { [weak self] completed, total, message in
                    DispatchQueue.main.async {
                        self?.testerProgress = "\(completed)/\(total) · \(message)"
                    }
                },
                onResult: { [weak self] result in
                    DispatchQueue.main.async {
                        self?.testerResults.append(result)
                    }
                }
            )
            DispatchQueue.main.async { [weak self] in
                guard let self = self else { return }
                self.testerResults = results
                self.isTesting = false
                let passed = results.filter { $0.passed }.count
                self.testerProgress = "Finished: \(passed)/\(results.count) passed"
            }
        }
    }

    // MARK: - Helpers

    /// Darwin errno values; Linux values are included because the same core
    /// also runs in the CI test harness.
    static func errnoText(_ code: Int32) -> String {
        switch Int(code) {
        case 0:
            return "OK"
        case -48, -98:
            return "port already in use (EADDRINUSE, \(code))"
        case -13:
            return "permission denied (EACCES, \(code))"
        case -12:
            return "out of memory (ENOMEM, \(code))"
        case -22:
            return "invalid configuration (EINVAL, \(code))"
        case -9:
            return "bad file descriptor (EBADF, \(code))"
        default:
            return "error \(code)"
        }
    }
}
