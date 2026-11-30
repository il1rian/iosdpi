import Foundation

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

/// The single Swift facade over the C engine. All engine calls and all
/// fixed-size string helpers live here so the rest of the app never has to
/// deal with C tuples or opaque pointers.
final class CoreBridge {
    static let shared = CoreBridge()

    /// NULL unless the engine was created and started successfully.
    private(set) var core: OpaquePointer?

    private let stateLock = NSLock()
    private let logLock = NSLock()
    private var ring: [String] = []
    private let ringLimit = 500
    private var lastConfig: dpi_config_t?

    /// Called on the main queue for every log line.
    var onLog: ((String) -> Void)?

    private init() {}

    // MARK: - Lifecycle

    /// Create + start the engine. Returns 0 or a negative errno-style value.
    func start(config: dpi_config_t) -> Int32 {
        stateLock.lock()
        defer { stateLock.unlock() }

        if core != nil { return 0 }

        var cfg = config
        let user = Unmanaged.passUnretained(self).toOpaque()
        guard let handle = dpicore_create(&cfg, dpiLogTrampoline, user) else {
            return -12 // -ENOMEM
        }
        let rc = dpicore_start(handle)
        if rc != 0 {
            dpicore_destroy(handle)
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
        core = nil
        lastConfig = nil
        return rc
    }

    /// Live strategy update. Listener ports cannot change while running.
    @discardableResult
    func update(config: dpi_config_t) -> Int32 {
        stateLock.lock()
        defer { stateLock.unlock() }

        guard let handle = core else { return -22 } // -EINVAL
        var cfg = config
        let rc = dpicore_update_config(handle, &cfg)
        if rc == 0 { lastConfig = config }
        return rc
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

    func receiveLog(level: dpi_log_level_t, text: String) {
        let tag: String
        switch level.rawValue {
        case 0: tag = "TRACE"
        case 1: tag = "DEBUG"
        case 2: tag = "INFO"
        case 3: tag = "WARN"
        default: tag = "ERROR"
        }
        let line = "\(CoreBridge.logTimeFormatter.string(from: Date())) [\(tag)] \(text)"
        appendToRing(line)
        DispatchQueue.main.async { [weak self] in
            self?.onLog?(line)
        }
    }

    /// Local (non-C) status line, delivered through the same path as C logs.
    func note(_ text: String) {
        receiveLog(level: dpi_log_level_t(rawValue: dpi_log_level_t.RawValue(2)), text: text)
    }

    func snapshotLogs() -> [String] {
        logLock.lock()
        defer { logLock.unlock() }
        return ring
    }

    func clearLogs() {
        logLock.lock()
        ring.removeAll()
        logLock.unlock()
    }

    private func appendToRing(_ line: String) {
        logLock.lock()
        ring.append(line)
        if ring.count > ringLimit {
            ring.removeFirst(ring.count - ringLimit)
        }
        logLock.unlock()
    }

    private static let logTimeFormatter: DateFormatter = {
        let formatter = DateFormatter()
        formatter.locale = Locale(identifier: "en_US_POSIX")
        formatter.dateFormat = "HH:mm:ss"
        return formatter
    }()
}
