import Darwin
import Foundation

struct LogEntry: Identifiable, Equatable, Sendable {
    enum Level: String, Sendable {
        case trace = "TRACE"
        case debug = "DEBUG"
        case info = "INFO"
        case warn = "WARN"
        case error = "ERROR"
    }

    let id: UInt64
    let timestamp: String
    let level: Level
    let message: String

    var formattedLine: String {
        "\(timestamp) [\(level.rawValue)] \(message)"
    }
}

/// C log callback. This MUST be a top-level function with no captures so Swift
/// can hand its address to `dpicore_create`.
private func dpiLogTrampoline(level: dpi_log_level_t,
                              msg: UnsafePointer<CChar>?,
                              user: UnsafeMutableRawPointer?) {
    guard let user = user else { return }
    let bridge = Unmanaged<CoreBridge>.fromOpaque(user).takeUnretainedValue()
    let text = msg.map { String(cString: $0) } ?? ""
    bridge.receiveLog(level: level, text: text)
}

/// C DoH callback. Runs on a C DNS worker pthread (never on the event loop).
private func dpiDoHTrampoline(hostname: UnsafePointer<CChar>?,
                              ipOut: UnsafeMutablePointer<CChar>?,
                              ipOutLen: Int,
                              user: UnsafeMutableRawPointer?) -> Int32 {
    guard let hostname, let ipOut, ipOutLen > 0, let user else {
        return -EINVAL
    }
    let bridge = Unmanaged<CoreBridge>.fromOpaque(user).takeUnretainedValue()
    let host = String(cString: hostname)
    return bridge.performDoHQuery(host: host, ipOut: ipOut, ipOutLen: ipOutLen)
}

/// The single Swift facade over the C engine. All engine calls and all
/// fixed-size string helpers live here so the rest of the app never has to
/// deal with C tuples or opaque pointers.
final class CoreBridge: @unchecked Sendable {
    static let shared = CoreBridge()

    /// NULL unless the engine was created and started successfully.
    private(set) var core: OpaquePointer?

    private let stateLock = NSLock()
    private let logLock = NSLock()
    private let dohResolver = DoHResolver()
    private let lifecycleQueue = DispatchQueue(label: "com.iosdpi.core.lifecycle", qos: .userInitiated)
    private var ring: [LogEntry] = []
    private var pendingEntries: [LogEntry] = []
    private var flushScheduled = false
    private var nextLogID: UInt64 = 1
    private var logGeneration: UInt64 = 0
    private let ringLimit = 500
    private var lastConfig: dpi_config_t?
    private var logHandler: (@MainActor @Sendable ([LogEntry], UInt64) -> Void)?

    private init() {}

    // MARK: - Lifecycle

    /// Create + start the engine. Returns 0 or a negative errno-style value.
    func start(config: dpi_config_t) -> Int32 {
        stateLock.lock()
        defer { stateLock.unlock() }

        if core != nil { return 0 }

        var cfg = config
        let user = Unmanaged.passUnretained(self).toOpaque()
        let dnsStr = dnsServer(in: config)
        dohResolver.setEndpoint(urlString: dnsStr)

        guard let handle = dpicore_create(&cfg, dpiLogTrampoline, user) else {
            dohResolver.setEndpoint(urlString: "")
            return -12 // -ENOMEM
        }
        if dohResolver.hasEndpoint {
            dpicore_set_doh_callback(handle, dpiDoHTrampoline, user)
        } else {
            dpicore_set_doh_callback(handle, nil, nil)
        }
        let rc = dpicore_start(handle)
        if rc != 0 {
            dpicore_destroy(handle)
            dohResolver.setEndpoint(urlString: "")
            return rc
        }
        core = handle
        lastConfig = config
        return 0
    }

    /// Stop + destroy. Safe to call when already stopped.
    @discardableResult
    func stop() -> Int32 {
        stateLock.lock()
        defer { stateLock.unlock() }

        guard let handle = core else { return 0 }
        let rc = dpicore_stop(handle)
        dpicore_destroy(handle)
        dohResolver.setEndpoint(urlString: "")
        core = nil
        lastConfig = nil
        return rc
    }

    /// Non-blocking lifecycle helpers serialized off the main thread so
    /// pthread_join on DNS/engine threads never stalls UI rendering.
    func startAsync(config: dpi_config_t) async -> Int32 {
        await withCheckedContinuation { continuation in
            lifecycleQueue.async {
                continuation.resume(returning: self.start(config: config))
            }
        }
    }

    func stopAsync() async -> Int32 {
        await withCheckedContinuation { continuation in
            lifecycleQueue.async {
                continuation.resume(returning: self.stop())
            }
        }
    }

    func restartAsync(config: dpi_config_t) async -> Int32 {
        await withCheckedContinuation { continuation in
            lifecycleQueue.async {
                _ = self.stop()
                continuation.resume(returning: self.start(config: config))
            }
        }
    }

    /// Live strategy and DNS update. Listener ports cannot change while running.
    @discardableResult
    func update(config: dpi_config_t) -> Int32 {
        stateLock.lock()
        defer { stateLock.unlock() }

        guard let handle = core else { return -22 } // -EINVAL
        var cfg = config
        let dnsStr = dnsServer(in: config)
        dohResolver.setEndpoint(urlString: dnsStr)
        let user = Unmanaged.passUnretained(self).toOpaque()
        if dohResolver.hasEndpoint {
            dpicore_set_doh_callback(handle, dpiDoHTrampoline, user)
        } else {
            dpicore_set_doh_callback(handle, nil, nil)
        }
        let rc = dpicore_update_config(handle, &cfg)
        if rc == 0 { lastConfig = config }
        return rc
    }

    func flushDNSCache() {
        stateLock.lock()
        defer { stateLock.unlock() }
        guard let handle = core else { return }
        dpicore_flush_dns_cache(handle)
    }

    func performDoHQuery(host: String, ipOut: UnsafeMutablePointer<CChar>, ipOutLen: Int) -> Int32 {
        switch dohResolver.resolve(hostname: host) {
        case .success(let ip):
            let utf8 = Array(ip.utf8)
            guard utf8.count < ipOutLen else {
                receiveLog(
                    level: dpi_log_level_t(rawValue: 3),
                    text: "[WARN] dns: DoH IP '\(ip)' exceeds buffer for \(host)"
                )
                return -ENOSPC
            }
            for i in 0..<utf8.count {
                ipOut[i] = CChar(bitPattern: utf8[i])
            }
            ipOut[utf8.count] = 0
            return 0
        case .failure(let err):
            let endpoint = dohResolver.currentEndpointString ?? "DoH"
            receiveLog(
                level: dpi_log_level_t(rawValue: 3),
                text: "[WARN] dns: DoH query via \(endpoint) failed for \(host): \(err.detail)"
            )
            return err.code < 0 ? err.code : -EHOSTUNREACH
        }
    }

    /// Snapshot of the last successfully applied config, for tester restore.
    func currentConfig() -> dpi_config_t? {
        stateLock.lock()
        defer { stateLock.unlock() }
        return lastConfig
    }

    // MARK: - Stats + ports

    func stats() -> dpi_stats_t {
        var st = dpi_stats_t()
        stateLock.lock()
        if let handle = core {
            _ = dpicore_get_stats(handle, &st)
        }
        stateLock.unlock()
        return st
    }

    /// Non-blocking stats read for the UI poll timer; returns nil if a
    /// lifecycle transition currently holds `stateLock`.
    func statsIfAvailable() -> dpi_stats_t? {
        guard stateLock.try() else { return nil }
        defer { stateLock.unlock() }
        guard let handle = core else { return nil }
        var st = dpi_stats_t()
        _ = dpicore_get_stats(handle, &st)
        return st
    }

    var httpPort: UInt16 {
        stateLock.lock()
        defer { stateLock.unlock() }
        guard let handle = core else { return 0 }
        return dpicore_http_port(handle)
    }

    var socksPort: UInt16 {
        stateLock.lock()
        defer { stateLock.unlock() }
        guard let handle = core else { return 0 }
        return dpicore_socks_port(handle)
    }

    var pacPort: UInt16 {
        stateLock.lock()
        defer { stateLock.unlock() }
        guard let handle = core else { return 0 }
        return dpicore_pac_port(handle)
    }

    // MARK: - Config helpers (the only string/tuple handling in the app)

    func makeDefaultConfig() -> dpi_config_t {
        var cfg = dpi_config_t()
        dpi_config_default(&cfg)
        return cfg
    }

    @discardableResult
    func applyPreset(rawValue: Int, to cfg: inout dpi_config_t) -> Int32 {
        let preset = dpi_preset_t(rawValue: dpi_preset_t.RawValue(rawValue))
        return Int32(dpi_config_apply_preset(&cfg, preset))
    }

    /// Default config with one preset applied. Used by the strategy tester.
    func makePresetConfig(rawValue: Int) -> dpi_config_t {
        var cfg = makeDefaultConfig()
        _ = applyPreset(rawValue: rawValue, to: &cfg)
        return cfg
    }

    func presetName(rawValue: Int) -> String {
        let preset = dpi_preset_t(rawValue: dpi_preset_t.RawValue(rawValue))
        return String(cString: dpi_preset_name(preset))
    }

    var versionString: String {
        String(cString: dpi_version_string())
    }

    func setBindAddr(_ value: String, in cfg: inout dpi_config_t) {
        value.withCString { ptr in
            dpi_config_set_bind_addr(&cfg, ptr)
        }
    }

    func setDNSServer(_ value: String, in cfg: inout dpi_config_t) {
        value.withCString { ptr in
            dpi_config_set_dns_server(&cfg, ptr)
        }
    }

    func setPACBypass(_ value: String, in cfg: inout dpi_config_t) {
        value.withCString { ptr in
            dpi_config_set_pac_bypass(&cfg, ptr)
        }
    }

    func bindAddr(in config: dpi_config_t) -> String {
        var cfg = config
        return String(cString: dpi_config_get_bind_addr(&cfg))
    }

    func dnsServer(in config: dpi_config_t) -> String {
        var cfg = config
        return String(cString: dpi_config_get_dns_server(&cfg))
    }

    func pacBypass(in config: dpi_config_t) -> String {
        var cfg = config
        return String(cString: dpi_config_get_pac_bypass(&cfg))
    }

    // MARK: - Log ring

    func attachLogHandler(
        _ handler: @escaping @MainActor @Sendable ([LogEntry], UInt64) -> Void
    ) -> (entries: [LogEntry], generation: UInt64) {
        logLock.lock()
        logHandler = handler
        pendingEntries.removeAll(keepingCapacity: true)
        flushScheduled = false
        let snapshot = ring
        let generation = logGeneration
        logLock.unlock()
        return (snapshot, generation)
    }

    func receiveLog(level: dpi_log_level_t, text: String) {
        let mappedLevel: LogEntry.Level
        switch level.rawValue {
        case 0: mappedLevel = .trace
        case 1: mappedLevel = .debug
        case 2: mappedLevel = .info
        case 3: mappedLevel = .warn
        default: mappedLevel = .error
        }

        var shouldSchedule = false
        logLock.lock()
        let timestamp = CoreBridge.logTimeFormatter.string(from: Date())
        let entry = LogEntry(
            id: nextLogID,
            timestamp: timestamp,
            level: mappedLevel,
            message: text
        )
        nextLogID &+= 1
        ring.append(entry)
        if ring.count > ringLimit {
            ring.removeFirst(ring.count - ringLimit)
        }
        pendingEntries.append(entry)
        if pendingEntries.count > ringLimit {
            pendingEntries.removeFirst(pendingEntries.count - ringLimit)
        }
        if !flushScheduled, logHandler != nil {
            flushScheduled = true
            shouldSchedule = true
        }
        logLock.unlock()

        if shouldSchedule {
            Task { @MainActor [weak self] in
                self?.flushPendingLogs()
            }
        }
    }

    /// Local (non-C) status line, delivered through the same path as C logs.
    func note(_ text: String) {
        receiveLog(level: dpi_log_level_t(rawValue: dpi_log_level_t.RawValue(2)), text: text)
    }

    func snapshotLogs() -> [LogEntry] {
        logLock.lock()
        defer { logLock.unlock() }
        return ring
    }

    @discardableResult
    func clearLogs() -> UInt64 {
        logLock.lock()
        ring.removeAll(keepingCapacity: false)
        pendingEntries.removeAll(keepingCapacity: false)
        flushScheduled = false
        logGeneration &+= 1
        let generation = logGeneration
        logLock.unlock()
        return generation
    }

    @MainActor
    private func flushPendingLogs() {
        logLock.lock()
        let batch = pendingEntries
        let generation = logGeneration
        let handler = logHandler
        pendingEntries.removeAll(keepingCapacity: true)
        flushScheduled = false
        logLock.unlock()

        guard !batch.isEmpty, let handler = handler else { return }
        handler(batch, generation)
    }

    private static let logTimeFormatter: DateFormatter = {
        let formatter = DateFormatter()
        formatter.locale = Locale(identifier: "en_US_POSIX")
        formatter.dateFormat = "HH:mm:ss"
        return formatter
    }()
}
