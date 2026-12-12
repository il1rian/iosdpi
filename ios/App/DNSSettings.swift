import Darwin
import Foundation

/// Built-in DNS presets + System Default + Custom (DoH HTTPS or UDP IP[:port]).
enum DNSProvider: String, CaseIterable, Identifiable, Sendable {
    case system
    case cloudflare
    case google
    case quad9
    case adguard
    case custom

    var id: String { rawValue }

    var displayName: String {
        switch self {
        case .system: return String(localized: "System Default")
        case .cloudflare: return "Cloudflare DoH"
        case .google: return "Google DoH"
        case .quad9: return "Quad9 DoH"
        case .adguard: return "AdGuard DoH"
        case .custom: return String(localized: "Custom")
        }
    }

    var subtitle: String {
        switch self {
        case .system: return String(localized: "OS resolver (subject to ISP DNS blocking)")
        case .cloudflare: return "https://1.1.1.1/dns-query"
        case .google: return "https://8.8.8.8/dns-query"
        case .quad9: return "https://9.9.9.9/dns-query"
        case .adguard: return "https://94.140.14.14/dns-query"
        case .custom: return String(localized: "DoH (https://…) or UDP (IP / IP:port)")
        }
    }

    var endpoint: String? {
        switch self {
        case .system: return ""
        case .cloudflare: return "https://1.1.1.1/dns-query"
        case .google: return "https://8.8.8.8/dns-query"
        case .quad9: return "https://9.9.9.9/dns-query"
        case .adguard: return "https://94.140.14.14/dns-query"
        case .custom: return nil
        }
    }
}

enum DNSEndpointValidation: Equatable, Sendable {
    case valid(normalized: String, isDoH: Bool, usesDomainHost: Bool)
    case invalid(String)

    var isValid: Bool {
        if case .valid = self { return true }
        return false
    }

    var errorMessage: String? {
        if case .invalid(let msg) = self { return msg }
        return nil
    }
}

enum DNSEndpointParser {
    static func validate(_ raw: String) -> DNSEndpointValidation {
        let trimmed = raw.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !trimmed.isEmpty else {
            return .invalid(String(localized: "Enter a DoH URL (https://…) or UDP IP[:port]."))
        }
        let maxLen = Int(DPI_MAX_DNS_SERVER) - 1
        guard trimmed.utf8.count <= maxLen else {
            return .invalid(String(localized: "DNS address is too long (max \(maxLen) characters)."))
        }
        if trimmed.unicodeScalars.contains(where: { $0.value <= 0x20 || $0.value >= 0x7f }) {
            return .invalid(String(localized: "DNS address cannot contain spaces or non-ASCII characters."))
        }

        let lower = trimmed.lowercased()
        if lower.hasPrefix("http://") {
            return .invalid(String(localized: "DoH requires https:// (plain http:// is not supported)."))
        }

        if lower.hasPrefix("https://") {
            guard let components = URLComponents(string: trimmed),
                  components.scheme?.lowercased() == "https",
                  let host = components.host, !host.isEmpty else {
                return .invalid(String(localized: "Enter a valid https:// DoH URL, e.g. https://1.1.1.1/dns-query."))
            }
            if components.user != nil || components.password != nil {
                return .invalid(String(localized: "DoH URL cannot contain a username or password."))
            }
            if let port = components.port, !(1...65535).contains(port) {
                return .invalid(String(localized: "DoH port must be between 1 and 65535."))
            }
            guard URL(string: trimmed) != nil,
                  dpi_dns_classify_server(trimmed) == DPI_DNS_DOH else {
                return .invalid(String(localized: "Enter a valid https:// DoH URL, e.g. https://1.1.1.1/dns-query."))
            }
            let strippedHost = host.trimmingCharacters(in: CharacterSet(charactersIn: "[]"))
            let isIPLiteral = dpi_dns_classify_server(strippedHost) == DPI_DNS_UDP
            return .valid(normalized: trimmed, isDoH: true, usesDomainHost: !isIPLiteral)
        }

        if trimmed.contains("://") {
            return .invalid(String(localized: "Unsupported URL scheme. Use https:// for DoH, or enter a UDP IP[:port]."))
        }

        if trimmed.hasPrefix("[") {
            guard let closeIdx = trimmed.firstIndex(of: "]") else {
                return .invalid(String(localized: "Missing closing ']' in IPv6 address."))
            }
            let afterBracket = trimmed.index(after: closeIdx)
            if afterBracket < trimmed.endIndex {
                guard trimmed[afterBracket] == ":" else {
                    return .invalid(String(localized: "Expected ':port' after ']' in IPv6 address."))
                }
                let portStr = String(trimmed[trimmed.index(after: afterBracket)...])
                guard let port = Int(portStr), (1...65535).contains(port),
                      portStr.allSatisfy(\.isNumber) else {
                    return .invalid(String(localized: "Port must be between 1 and 65535."))
                }
            }
        } else {
            let colonCount = trimmed.filter { $0 == ":" }.count
            if colonCount == 1, let colonIdx = trimmed.firstIndex(of: ":") {
                let portStr = String(trimmed[trimmed.index(after: colonIdx)...])
                guard !portStr.isEmpty,
                      portStr.allSatisfy(\.isNumber),
                      let port = Int(portStr),
                      (1...65535).contains(port) else {
                    return .invalid(String(localized: "Port must be between 1 and 65535."))
                }
            }
        }

        guard dpi_dns_classify_server(trimmed) == DPI_DNS_UDP else {
            return .invalid(String(localized: "Enter a valid IPv4/IPv6 address (e.g. 208.67.222.222:443 or [2606:4700:4700::1111]:5353)."))
        }
        return .valid(normalized: trimmed, isDoH: false, usesDomainHost: false)
    }

    static func isDoH(_ server: String) -> Bool {
        server.trimmingCharacters(in: .whitespacesAndNewlines)
            .lowercased()
            .hasPrefix("https://")
    }
}

struct DoHError: Error, Sendable {
    let code: Int32
    let detail: String
}

private final class DoHQueryBox: @unchecked Sendable {
    private let lock = NSLock()
    private var data: Data?
    private var response: URLResponse?
    private var error: Error?

    func set(data: Data?, response: URLResponse?, error: Error?) {
        lock.lock()
        self.data = data
        self.response = response
        self.error = error
        lock.unlock()
    }

    func get() -> (data: Data?, response: URLResponse?, error: Error?) {
        lock.lock()
        defer { lock.unlock() }
        return (data, response, error)
    }
}

/// RFC 8484 DNS-over-HTTPS transport backed by an ephemeral URLSession whose
/// proxy dictionary is explicitly empty so requests never loop back through
/// `127.0.0.1:<httpPort>`.
final class DoHResolver: @unchecked Sendable {
    private let lock = NSLock()
    private var endpointURL: URL?
    private let session: URLSession

    init() {
        let config = URLSessionConfiguration.ephemeral
        config.connectionProxyDictionary = [:] // CRITICAL: bypass system Wi-Fi proxy to avoid infinite loop
        config.timeoutIntervalForRequest = 4.5
        config.timeoutIntervalForResource = 5.0
        config.waitsForConnectivity = false
        config.requestCachePolicy = .reloadIgnoringLocalCacheData
        config.urlCache = nil
        config.httpShouldSetCookies = false
        config.httpCookieAcceptPolicy = .never
        self.session = URLSession(configuration: config)
    }

    func setEndpoint(urlString: String) {
        let trimmed = urlString.trimmingCharacters(in: .whitespacesAndNewlines)
        let parsed: URL?
        if trimmed.lowercased().hasPrefix("https://"),
           dpi_dns_classify_server(trimmed) == DPI_DNS_DOH,
           let url = URL(string: trimmed) {
            parsed = url
        } else {
            parsed = nil
        }

        lock.lock()
        endpointURL = parsed
        lock.unlock()
    }

    var hasEndpoint: Bool {
        lock.lock()
        defer { lock.unlock() }
        return endpointURL != nil
    }

    var currentEndpointString: String? {
        lock.lock()
        defer { lock.unlock() }
        return endpointURL?.absoluteString
    }

    /// Invoked on a C DNS worker pthread (never on the kqueue/poll event loop).
    func resolve(hostname: String) -> Result<String, DoHError> {
        lock.lock()
        let endpoint = endpointURL
        lock.unlock()

        guard let endpoint else {
            return .failure(DoHError(code: -EINVAL, detail: "no DoH endpoint configured"))
        }

        let aResult = queryWire(endpoint: endpoint, hostname: hostname, qtype: 1)
        switch aResult {
        case .success:
            return aResult
        case .failure(let err):
            if err.code == -ENOENT {
                return queryWire(endpoint: endpoint, hostname: hostname, qtype: 28)
            }
            return .failure(err)
        }
    }

    private func queryWire(endpoint: URL, hostname: String, qtype: UInt16) -> Result<String, DoHError> {
        var queryBuf = [UInt8](repeating: 0, count: 512)
        var queryLen = 0
        let buildRC = hostname.withCString { hostPtr in
            queryBuf.withUnsafeMutableBufferPointer { bufPtr in
                dpi_dns_build_query_type(hostPtr, 0, qtype, bufPtr.baseAddress, bufPtr.count, &queryLen)
            }
        }
        guard buildRC == 0, queryLen > 0 else {
            return .failure(DoHError(code: buildRC != 0 ? buildRC : -EINVAL, detail: "invalid hostname"))
        }

        var request = URLRequest(url: endpoint)
        request.httpMethod = "POST"
        request.setValue("application/dns-message", forHTTPHeaderField: "Content-Type")
        request.setValue("application/dns-message", forHTTPHeaderField: "Accept")
        request.httpBody = Data(queryBuf.prefix(queryLen))
        request.cachePolicy = .reloadIgnoringLocalCacheData
        request.timeoutInterval = 4.5

        let sem = DispatchSemaphore(value: 0)
        let box = DoHQueryBox()
        let task = session.dataTask(with: request) { data, response, error in
            box.set(data: data, response: response, error: error)
            sem.signal()
        }
        task.resume()

        if sem.wait(timeout: .now() + 5.0) == .timedOut {
            task.cancel()
            return .failure(DoHError(code: -ETIMEDOUT, detail: "DoH request timed out"))
        }

        let outcome = box.get()
        if let error = outcome.error {
            let ns = error as NSError
            return .failure(DoHError(code: -EHOSTUNREACH, detail: "\(ns.domain) (\(ns.code)): \(ns.localizedDescription)"))
        }
        guard let http = outcome.response as? HTTPURLResponse else {
            return .failure(DoHError(code: -EIO, detail: "missing HTTP response"))
        }
        guard http.statusCode == 200 else {
            return .failure(DoHError(code: -EPROTO, detail: "HTTP \(http.statusCode)"))
        }
        guard let respData = outcome.data, !respData.isEmpty else {
            return .failure(DoHError(code: -EPROTO, detail: "empty DoH response"))
        }

        let respBytes = [UInt8](respData)
        var ipBuf = [CChar](repeating: 0, count: 128)
        let parseRC: Int32 = respBytes.withUnsafeBufferPointer { bytesPtr in
            ipBuf.withUnsafeMutableBufferPointer { outPtr in
                dpi_dns_parse_answer_ip(bytesPtr.baseAddress, bytesPtr.count, 0, outPtr.baseAddress, outPtr.count)
            }
        }
        if parseRC == 0 {
            return .success(String(cString: ipBuf))
        }
        let reason = parseRC == -ENOENT ? "no A/AAAA records" : "invalid DNS answer (\(parseRC))"
        return .failure(DoHError(code: parseRC, detail: reason))
    }
}
