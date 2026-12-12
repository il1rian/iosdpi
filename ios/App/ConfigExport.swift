import Foundation

/// User-facing failures for shareable-config parsing and validation.
///
/// Every case carries a short message a person can act on. Parsing never
/// crashes on malformed input: bad data is reported through these cases.
enum ShareableConfigError: Error, Equatable, Sendable {
    case emptyInput
    case unsupportedVersion(Int)
    case malformedShareLink
    case malformedData
    case invalidField(String)

    var userMessage: String {
        switch self {
        case .emptyInput:
            return String(localized: "Paste a share link or JSON config first.")
        case .unsupportedVersion(let version):
            return String(localized: "This config uses version \(version), but this app supports version \(ShareableConfig.currentVersion). Update iosdpi to import it.")
        case .malformedShareLink:
            return String(localized: "This share link could not be read. Copy the full iosdpi:// link again.")
        case .malformedData:
            return String(localized: "This config could not be read. Paste the full JSON exported from iosdpi.")
        case .invalidField(let message):
            return message
        }
    }
}

extension ShareableConfigError: LocalizedError {
    var errorDescription: String? { userMessage }
}

/// A versioned, shareable snapshot of every Custom tuning parameter.
///
/// Two representations are supported:
/// - Compact share link: `iosdpi://config?v=1&data=<base64url-compact-json>`
///   (the parser also accepts `iosdpi://v1/<base64url>`).
/// - Pretty JSON: human-readable, suitable for pasting into issues.
///
/// Decoding is resilient: fields missing from older/minor payloads fall back
/// to the app defaults, and unknown keys are ignored. Validation is strict
/// and happens separately in `validated(customDNSValidator:)`.
struct ShareableConfig: Codable, Equatable, Sendable {
    static let currentVersion = 1
    static let shareScheme = "iosdpi"

    /// Raw provider values accepted for `dnsProvider`. Mirrors the
    /// `DNSProvider` cases; kept as strings so this file stays free of any
    /// engine or UI dependencies and can be unit-tested standalone.
    static let knownDNSProviders: Set<String> = [
        "system", "cloudflare", "google", "quad9", "adguard", "custom"
    ]

    /// Returns a user-facing error message for a custom DNS string, or nil
    /// when the string is acceptable. The app passes its DNS endpoint parser;
    /// standalone tests pass a lightweight stub.
    typealias CustomDNSValidator = (String) -> String?

    let version: Int
    let ttl: Int
    let ttlDelayMs: Int
    let chunkDelayMs: Int
    let tcpSplitCount: Int
    let tlsRecordCount: Int
    let splitOffset: Int
    let initialWaitMs: Int
    let padTarget: Int
    let padEnabled: Bool
    let fastRetransmit: Bool
    let httpHostMixCase: Bool
    let httpHostMixSpace: Bool
    let oobInject: Bool
    let verbose: Bool
    /// Effective strategy bits that have no toggle in Custom tuning. They are
    /// inherited from the active preset, so they must travel with the config
    /// or the same numbers would behave differently on another device.
    let tlsRecordSplit: Bool
    let tcpSplit: Bool
    let ttlDisorder: Bool
    let dnsProvider: String
    let customDNSServer: String
    let pacBypass: String
    let httpPort: Int
    let socksPort: Int
    let pacPort: Int

    init(
        version: Int = ShareableConfig.currentVersion,
        ttl: Int = 1,
        ttlDelayMs: Int = 2,
        chunkDelayMs: Int = 1,
        tcpSplitCount: Int = 3,
        tlsRecordCount: Int = 2,
        splitOffset: Int = 0,
        initialWaitMs: Int = 120,
        padTarget: Int = 0,
        padEnabled: Bool = false,
        fastRetransmit: Bool = true,
        httpHostMixCase: Bool = false,
        httpHostMixSpace: Bool = false,
        oobInject: Bool = false,
        verbose: Bool = false,
        tlsRecordSplit: Bool = true,
        tcpSplit: Bool = true,
        ttlDisorder: Bool = false,
        dnsProvider: String = "system",
        customDNSServer: String = "",
        pacBypass: String = "",
        httpPort: Int = 8080,
        socksPort: Int = 10808,
        pacPort: Int = 8081
    ) {
        self.version = version
        self.ttl = ttl
        self.ttlDelayMs = ttlDelayMs
        self.chunkDelayMs = chunkDelayMs
        self.tcpSplitCount = tcpSplitCount
        self.tlsRecordCount = tlsRecordCount
        self.splitOffset = splitOffset
        self.initialWaitMs = initialWaitMs
        self.padTarget = padTarget
        self.padEnabled = padEnabled
        self.fastRetransmit = fastRetransmit
        self.httpHostMixCase = httpHostMixCase
        self.httpHostMixSpace = httpHostMixSpace
        self.oobInject = oobInject
        self.verbose = verbose
        self.tlsRecordSplit = tlsRecordSplit
        self.tcpSplit = tcpSplit
        self.ttlDisorder = ttlDisorder
        self.dnsProvider = dnsProvider
        self.customDNSServer = customDNSServer
        self.pacBypass = pacBypass
        self.httpPort = httpPort
        self.socksPort = socksPort
        self.pacPort = pacPort
    }

    private enum CodingKeys: String, CodingKey {
        case version
        case ttl
        case ttlDelayMs
        case chunkDelayMs
        case tcpSplitCount
        case tlsRecordCount
        case splitOffset
        case initialWaitMs
        case padTarget
        case padEnabled
        case fastRetransmit
        case httpHostMixCase
        case httpHostMixSpace
        case oobInject
        case verbose
        case tlsRecordSplit
        case tcpSplit
        case ttlDisorder
        case dnsProvider
        case customDNSServer
        case pacBypass
        case httpPort
        case socksPort
        case pacPort
    }

    /// Resilient decoding: missing fields (older or hand-trimmed payloads)
    /// fall back to the app defaults; unknown keys are ignored by the
    /// keyed container. A field present with the wrong type still fails.
    init(from decoder: Decoder) throws {
        let container = try decoder.container(keyedBy: CodingKeys.self)
        version = try container.decodeIfPresent(Int.self, forKey: .version) ?? Self.currentVersion
        ttl = try container.decodeIfPresent(Int.self, forKey: .ttl) ?? 1
        ttlDelayMs = try container.decodeIfPresent(Int.self, forKey: .ttlDelayMs) ?? 2
        chunkDelayMs = try container.decodeIfPresent(Int.self, forKey: .chunkDelayMs) ?? 1
        tcpSplitCount = try container.decodeIfPresent(Int.self, forKey: .tcpSplitCount) ?? 3
        tlsRecordCount = try container.decodeIfPresent(Int.self, forKey: .tlsRecordCount) ?? 2
        splitOffset = try container.decodeIfPresent(Int.self, forKey: .splitOffset) ?? 0
        initialWaitMs = try container.decodeIfPresent(Int.self, forKey: .initialWaitMs) ?? 120
        padTarget = try container.decodeIfPresent(Int.self, forKey: .padTarget) ?? 0
        padEnabled = try container.decodeIfPresent(Bool.self, forKey: .padEnabled) ?? false
        fastRetransmit = try container.decodeIfPresent(Bool.self, forKey: .fastRetransmit) ?? true
        httpHostMixCase = try container.decodeIfPresent(Bool.self, forKey: .httpHostMixCase) ?? false
        httpHostMixSpace = try container.decodeIfPresent(Bool.self, forKey: .httpHostMixSpace) ?? false
        oobInject = try container.decodeIfPresent(Bool.self, forKey: .oobInject) ?? false
        verbose = try container.decodeIfPresent(Bool.self, forKey: .verbose) ?? false
        tlsRecordSplit = try container.decodeIfPresent(Bool.self, forKey: .tlsRecordSplit) ?? true
        tcpSplit = try container.decodeIfPresent(Bool.self, forKey: .tcpSplit) ?? true
        ttlDisorder = try container.decodeIfPresent(Bool.self, forKey: .ttlDisorder) ?? false
        dnsProvider = try container.decodeIfPresent(String.self, forKey: .dnsProvider) ?? "system"
        customDNSServer = try container.decodeIfPresent(String.self, forKey: .customDNSServer) ?? ""
        pacBypass = try container.decodeIfPresent(String.self, forKey: .pacBypass) ?? ""
        httpPort = try container.decodeIfPresent(Int.self, forKey: .httpPort) ?? 8080
        socksPort = try container.decodeIfPresent(Int.self, forKey: .socksPort) ?? 10808
        pacPort = try container.decodeIfPresent(Int.self, forKey: .pacPort) ?? 8081
    }

    func encode(to encoder: Encoder) throws {
        var container = encoder.container(keyedBy: CodingKeys.self)
        try container.encode(version, forKey: .version)
        try container.encode(ttl, forKey: .ttl)
        try container.encode(ttlDelayMs, forKey: .ttlDelayMs)
        try container.encode(chunkDelayMs, forKey: .chunkDelayMs)
        try container.encode(tcpSplitCount, forKey: .tcpSplitCount)
        try container.encode(tlsRecordCount, forKey: .tlsRecordCount)
        try container.encode(splitOffset, forKey: .splitOffset)
        try container.encode(initialWaitMs, forKey: .initialWaitMs)
        try container.encode(padTarget, forKey: .padTarget)
        try container.encode(padEnabled, forKey: .padEnabled)
        try container.encode(fastRetransmit, forKey: .fastRetransmit)
        try container.encode(httpHostMixCase, forKey: .httpHostMixCase)
        try container.encode(httpHostMixSpace, forKey: .httpHostMixSpace)
        try container.encode(oobInject, forKey: .oobInject)
        try container.encode(verbose, forKey: .verbose)
        try container.encode(tlsRecordSplit, forKey: .tlsRecordSplit)
        try container.encode(tcpSplit, forKey: .tcpSplit)
        try container.encode(ttlDisorder, forKey: .ttlDisorder)
        try container.encode(dnsProvider, forKey: .dnsProvider)
        try container.encode(customDNSServer, forKey: .customDNSServer)
        try container.encode(pacBypass, forKey: .pacBypass)
        try container.encode(httpPort, forKey: .httpPort)
        try container.encode(socksPort, forKey: .socksPort)
        try container.encode(pacPort, forKey: .pacPort)
    }

    // MARK: - Validation

    /// Strictly validates every field against the ranges the Custom tuning
    /// controls allow, and returns a copy with string fields normalised
    /// (trimmed; provider lower-cased). Throws `ShareableConfigError` with a
    /// user-facing message on the first problem found.
    func validated(customDNSValidator: CustomDNSValidator? = nil) throws -> ShareableConfig {
        guard version == Self.currentVersion else {
            throw ShareableConfigError.unsupportedVersion(version)
        }

        func requireRange(_ value: Int, _ range: ClosedRange<Int>, _ name: String) throws {
            guard range.contains(value) else {
                throw ShareableConfigError.invalidField(
                    "\(name) must be between \(range.lowerBound) and \(range.upperBound) (got \(value))."
                )
            }
        }

        try requireRange(ttl, 1...6, "TTL")
        try requireRange(ttlDelayMs, 1...20, "TTL delay")
        try requireRange(chunkDelayMs, 0...10, "Chunk delay")
        try requireRange(tcpSplitCount, 2...8, "TCP split count")
        try requireRange(tlsRecordCount, 2...4, "TLS record count")
        try requireRange(splitOffset, 0...2048, "Split offset")
        try requireRange(initialWaitMs, 10...1000, "Initial wait")
        try requireRange(padTarget, 0...2048, "Pad target")
        try requireRange(httpPort, 1024...65535, "HTTP port")
        try requireRange(socksPort, 1024...65535, "SOCKS5 port")
        try requireRange(pacPort, 1024...65535, "PAC port")
        guard Set([httpPort, socksPort, pacPort]).count == 3 else {
            throw ShareableConfigError.invalidField("HTTP, SOCKS5, and PAC ports must all be different.")
        }

        let normalisedPACBypass = pacBypass.trimmingCharacters(in: .whitespacesAndNewlines)
        guard normalisedPACBypass.utf8.count <= 511 else {
            throw ShareableConfigError.invalidField("PAC bypass list is too long (max 511 characters).")
        }
        guard !normalisedPACBypass.unicodeScalars.contains(where: { $0.value < 0x20 || $0.value == 0x7f }) else {
            throw ShareableConfigError.invalidField("PAC bypass list cannot contain line breaks or control characters.")
        }

        let normalisedProvider = dnsProvider
            .trimmingCharacters(in: .whitespacesAndNewlines)
            .lowercased()
        guard Self.knownDNSProviders.contains(normalisedProvider) else {
            throw ShareableConfigError.invalidField("Unknown DNS provider \"\(dnsProvider)\".")
        }

        let normalisedCustomDNS = customDNSServer.trimmingCharacters(in: .whitespacesAndNewlines)
        if normalisedProvider == "custom" {
            guard !normalisedCustomDNS.isEmpty else {
                throw ShareableConfigError.invalidField("Custom DNS is empty. Enter a DoH URL or UDP address, or choose another DNS provider.")
            }
            if let customDNSValidator {
                if let message = customDNSValidator(normalisedCustomDNS) {
                    throw ShareableConfigError.invalidField("Custom DNS: \(message)")
                }
            } else {
                // Structural fallback when no app validator is supplied.
                let hasForbiddenCharacter = normalisedCustomDNS.unicodeScalars.contains {
                    $0.value <= 0x20 || $0.value >= 0x7f
                }
                guard normalisedCustomDNS.utf8.count <= 255, !hasForbiddenCharacter else {
                    throw ShareableConfigError.invalidField("Custom DNS address is invalid.")
                }
            }
        }

        return ShareableConfig(
            version: version,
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
            tlsRecordSplit: tlsRecordSplit,
            tcpSplit: tcpSplit,
            ttlDisorder: ttlDisorder,
            dnsProvider: normalisedProvider,
            customDNSServer: normalisedCustomDNS,
            pacBypass: normalisedPACBypass,
            httpPort: httpPort,
            socksPort: socksPort,
            pacPort: pacPort
        )
    }

    // MARK: - Encoding

    func jsonData(pretty: Bool) throws -> Data {
        let encoder = JSONEncoder()
        encoder.outputFormatting = pretty
            ? [.prettyPrinted, .sortedKeys, .withoutEscapingSlashes]
            : [.sortedKeys, .withoutEscapingSlashes]
        return try encoder.encode(self)
    }

    func jsonString(pretty: Bool) throws -> String {
        let data = try jsonData(pretty: pretty)
        return String(data: data, encoding: .utf8) ?? ""
    }

    /// Compact share link: `iosdpi://config?v=1&data=<base64url-json>`.
    func shareLink() throws -> String {
        let data = try jsonData(pretty: false)
        return "\(Self.shareScheme)://config?v=\(Self.currentVersion)&data=\(Self.base64URLEncoded(data))"
    }

    // MARK: - Decoding

    /// Accepts either a share link or raw JSON, ignoring surrounding
    /// whitespace and newlines. Throws `ShareableConfigError` on any
    /// malformed, truncated, unsupported, or out-of-range input.
    static func decode(_ raw: String, customDNSValidator: CustomDNSValidator? = nil) throws -> ShareableConfig {
        let trimmed = raw.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !trimmed.isEmpty else {
            throw ShareableConfigError.emptyInput
        }

        let data: Data
        if trimmed.lowercased().hasPrefix("\(shareScheme)://") {
            data = try decodeShareLinkJSONData(trimmed)
        } else {
            data = Data(trimmed.utf8)
        }

        let decoded: ShareableConfig
        do {
            decoded = try JSONDecoder().decode(ShareableConfig.self, from: data)
        } catch {
            throw ShareableConfigError.malformedData
        }
        return try decoded.validated(customDNSValidator: customDNSValidator)
    }

    private static func decodeShareLinkJSONData(_ link: String) throws -> Data {
        guard let components = URLComponents(string: link),
              components.scheme?.lowercased() == shareScheme else {
            throw ShareableConfigError.malformedShareLink
        }

        var payload: String?
        if let queryItems = components.queryItems {
            if let versionItem = queryItems.first(where: { $0.name == "v" }) {
                guard let versionValue = versionItem.value.flatMap(Int.init) else {
                    throw ShareableConfigError.malformedShareLink
                }
                guard versionValue == currentVersion else {
                    throw ShareableConfigError.unsupportedVersion(versionValue)
                }
            }
            payload = queryItems.first(where: { $0.name == "data" })?.value
        }
        if let payload, !payload.isEmpty {
            return try base64URLDecodedData(payload)
        }

        // Path forms: iosdpi://v1/<data> and iosdpi://config/<data>.
        var segments: [String] = []
        if let host = components.host, !host.isEmpty {
            segments.append(host)
        }
        segments.append(contentsOf: components.path.split(separator: "/").map(String.init))
        guard segments.count >= 2 else {
            throw ShareableConfigError.malformedShareLink
        }
        let first = segments[0].lowercased()
        guard first == "v1" || first == "config" else {
            throw ShareableConfigError.malformedShareLink
        }
        let joined = segments.dropFirst().joined()
        guard !joined.isEmpty else {
            throw ShareableConfigError.malformedShareLink
        }
        return try base64URLDecodedData(joined)
    }

    private static func base64URLEncoded(_ data: Data) -> String {
        data.base64EncodedString()
            .replacingOccurrences(of: "+", with: "-")
            .replacingOccurrences(of: "/", with: "_")
            .replacingOccurrences(of: "=", with: "")
    }

    private static func base64URLDecodedData(_ payload: String) throws -> Data {
        var standard = payload
            .replacingOccurrences(of: "-", with: "+")
            .replacingOccurrences(of: "_", with: "/")
        guard standard.count % 4 != 1 else {
            throw ShareableConfigError.malformedShareLink
        }
        while standard.count % 4 != 0 {
            standard.append("=")
        }
        guard let data = Data(base64Encoded: standard), !data.isEmpty else {
            throw ShareableConfigError.malformedShareLink
        }
        return data
    }
}
