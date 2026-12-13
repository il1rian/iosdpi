import Foundation

#if canImport(Darwin)
import Darwin
#elseif canImport(Glibc)
import Glibc
#endif

// Standalone tests for ShareableConfig (ios/App/ConfigExport.swift).
//
// There is no Xcode test target in this repo, so these run with the plain
// Swift compiler, locally and in CI:
//   swiftc ios/App/ConfigExport.swift tools/config-export-tests/main.swift \
//       -o /tmp/config-export-tests && /tmp/config-export-tests

var passedCount = 0
var failedCount = 0

func check(_ condition: Bool, _ name: String) {
    if condition {
        passedCount += 1
        print("PASS  \(name)")
    } else {
        failedCount += 1
        print("FAIL  \(name)")
    }
}

func expectShareableError(_ name: String, _ body: () throws -> ShareableConfig) {
    do {
        _ = try body()
        check(false, "\(name) (no error thrown)")
    } catch is ShareableConfigError {
        check(true, name)
    } catch {
        check(false, "\(name) (unexpected error: \(error))")
    }
}

/// Lightweight stand-in for the app DNS validator.
let stubValidator: ShareableConfig.CustomDNSValidator = { raw in
    let trimmed = raw.trimmingCharacters(in: .whitespacesAndNewlines)
    if trimmed.hasPrefix("https://"), trimmed.contains("."), !trimmed.contains(" ") {
        return nil
    }
    let allowed = CharacterSet(charactersIn: "0123456789.:[]abcdefABCDEF")
    if !trimmed.isEmpty, trimmed.unicodeScalars.allSatisfy({ allowed.contains($0) }), trimmed.contains(".") {
        return nil
    }
    return "not a valid DNS endpoint"
}

func makeConfig(
    ttl: Int = 2,
    ttlDelayMs: Int = 5,
    chunkDelayMs: Int = 0,
    tcpSplitCount: Int = 4,
    tlsRecordCount: Int = 3,
    splitOffset: Int = 128,
    initialWaitMs: Int = 200,
    padTarget: Int = 512,
    padEnabled: Bool = true,
    fastRetransmit: Bool = false,
    httpHostMixCase: Bool = true,
    httpHostMixSpace: Bool = false,
    oobInject: Bool = true,
    verbose: Bool = true,
    tlsRecordSplit: Bool = true,
    tcpSplit: Bool = true,
    ttlDisorder: Bool = false,
    dnsProvider: String = "cloudflare",
    customDNSServer: String = "",
    pacBypass: String = "localhost,127.0.0.1",
    httpPort: Int = 8080,
    socksPort: Int = 10808,
    pacPort: Int = 8081
) -> ShareableConfig {
    ShareableConfig(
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
        dnsProvider: dnsProvider,
        customDNSServer: customDNSServer,
        pacBypass: pacBypass,
        httpPort: httpPort,
        socksPort: socksPort,
        pacPort: pacPort
    )
}

let sample = makeConfig()

// MARK: - JSON round-trip

do {
    let json = try sample.jsonString(pretty: true)
    check(json.contains("\"ttl\""), "pretty JSON contains fields")
    let decoded = try ShareableConfig.decode(json, customDNSValidator: stubValidator)
    check(decoded == sample, "pretty JSON round-trip")

    let compact = try sample.jsonString(pretty: false)
    let decodedCompact = try ShareableConfig.decode(compact, customDNSValidator: stubValidator)
    check(decodedCompact == sample, "compact JSON round-trip")

    let whitespacePadded = " \n\n  \(json)  \n"
    let decodedPadded = try ShareableConfig.decode(whitespacePadded, customDNSValidator: stubValidator)
    check(decodedPadded == sample, "JSON whitespace tolerance")
} catch {
    check(false, "JSON round-trip threw \(error)")
}

// MARK: - Share link round-trip

do {
    let link = try sample.shareLink()
    check(link.hasPrefix("iosdpi://config?v=1&data="), "share link primary form")
    let decoded = try ShareableConfig.decode(link, customDNSValidator: stubValidator)
    check(decoded == sample, "share link round-trip")

    let dataPart: String
    if let dataRange = link.range(of: "&data=") {
        dataPart = String(link[dataRange.upperBound...])
    } else {
        dataPart = ""
    }
    check(!dataPart.isEmpty, "share link carries data payload")
    let pathForm = "iosdpi://v1/\(dataPart)"
    let decodedPath = try ShareableConfig.decode(pathForm, customDNSValidator: stubValidator)
    check(decodedPath == sample, "share link v1 path form")

    let paddedLink = "\n  \(link) \n"
    let decodedPadded = try ShareableConfig.decode(paddedLink, customDNSValidator: stubValidator)
    check(decodedPadded == sample, "share link whitespace tolerance")
} catch {
    check(false, "share link round-trip threw \(error)")
}

// MARK: - Resilient decoding defaults

do {
    let minimal = try ShareableConfig.decode("{\"version\":1}", customDNSValidator: stubValidator)
    check(minimal.ttl == 1 && minimal.httpPort == 8080 && minimal.socksPort == 10808 && minimal.pacPort == 8081,
          "minimal JSON falls back to port/TTL defaults")
    check(minimal.dnsProvider == "system" && minimal.tcpSplitCount == 3 && minimal.tlsRecordCount == 2,
          "minimal JSON falls back to DNS/split defaults")

    let withUnknown = try ShareableConfig.decode(
        "{\"version\":1,\"futureField\":123,\"ttl\":3}",
        customDNSValidator: stubValidator
    )
    check(withUnknown.ttl == 3, "unknown JSON keys are ignored")
} catch {
    check(false, "resilient decoding threw \(error)")
}

// MARK: - Custom DNS

do {
    let custom = makeConfig(dnsProvider: "custom", customDNSServer: "https://1.1.1.1/dns-query")
    let validated = try custom.validated(customDNSValidator: stubValidator)
    check(validated.customDNSServer == "https://1.1.1.1/dns-query", "valid custom DNS accepted")
} catch {
    check(false, "valid custom DNS threw \(error)")
}

// MARK: - Boundary acceptance

do {
    let c = try makeConfig(ttl: 6, tlsRecordCount: 4, initialWaitMs: 1000)
        .validated(customDNSValidator: stubValidator)
    check(c.ttl == 6 && c.tlsRecordCount == 4 && c.initialWaitMs == 1000,
          "upper-bound TTL/TLS records/initial wait accepted")
} catch {
    check(false, "upper-bound TTL/TLS records/initial wait accepted (\(error))")
}
do {
    let pac = String(repeating: "a", count: 511)
    let c = try makeConfig(pacBypass: pac).validated(customDNSValidator: stubValidator)
    check(c.pacBypass == pac, "511-byte PAC bypass accepted")
} catch {
    check(false, "511-byte PAC bypass accepted (\(error))")
}
do {
    let c = try makeConfig(pacBypass: "quote\"and\\backslash.example")
        .validated(customDNSValidator: stubValidator)
    // Swift accepts quotes/backslashes by design; the C PAC escaper is
    // responsible for neutralizing them (covered by test_pac.c).
    check(c.pacBypass.contains("\""), "PAC bypass with quote/backslash accepted by Swift layer")
} catch {
    check(false, "PAC bypass with quote/backslash accepted by Swift layer (\(error))")
}

// MARK: - Rejection cases

expectShareableError("empty input rejected") {
    try ShareableConfig.decode("   \n ", customDNSValidator: stubValidator)
}
expectShareableError("garbage rejected") {
    try ShareableConfig.decode("hello there", customDNSValidator: stubValidator)
}
expectShareableError("truncated JSON rejected") {
    try ShareableConfig.decode("{\"version\":1,\"ttl\":", customDNSValidator: stubValidator)
}
expectShareableError("truncated share link data rejected") {
    try ShareableConfig.decode("iosdpi://config?v=1&data=abc*def", customDNSValidator: stubValidator)
}
expectShareableError("share link without data rejected") {
    try ShareableConfig.decode("iosdpi://config?v=1", customDNSValidator: stubValidator)
}
expectShareableError("unsupported JSON version rejected") {
    try ShareableConfig.decode("{\"version\":99}", customDNSValidator: stubValidator)
}
expectShareableError("unsupported share link version rejected") {
    let link = try sample.shareLink()
    let tampered = link.replacingOccurrences(of: "v=1", with: "v=2")
    return try ShareableConfig.decode(tampered, customDNSValidator: stubValidator)
}
expectShareableError("TTL out of range rejected") {
    try makeConfig(ttl: 99).validated(customDNSValidator: stubValidator)
}
expectShareableError("negative chunk delay rejected") {
    try makeConfig(chunkDelayMs: -1).validated(customDNSValidator: stubValidator)
}
expectShareableError("TCP split count out of range rejected") {
    try makeConfig(tcpSplitCount: 99).validated(customDNSValidator: stubValidator)
}
expectShareableError("TCP split count above core cap rejected") {
    try makeConfig(tcpSplitCount: 9).validated(customDNSValidator: stubValidator)
}
expectShareableError("split offset out of range rejected") {
    try makeConfig(splitOffset: 2049).validated(customDNSValidator: stubValidator)
}
expectShareableError("privileged port rejected") {
    try makeConfig(httpPort: 80).validated(customDNSValidator: stubValidator)
}
expectShareableError("duplicate ports rejected") {
    try makeConfig(socksPort: 8080).validated(customDNSValidator: stubValidator)
}
expectShareableError("over-long PAC bypass rejected") {
    try makeConfig(pacBypass: String(repeating: "a", count: 512)).validated(customDNSValidator: stubValidator)
}
expectShareableError("unknown DNS provider rejected") {
    try makeConfig(dnsProvider: "bogus").validated(customDNSValidator: stubValidator)
}
expectShareableError("empty custom DNS rejected") {
    try makeConfig(dnsProvider: "custom", customDNSServer: "   ").validated(customDNSValidator: stubValidator)
}
expectShareableError("invalid custom DNS rejected") {
    try makeConfig(dnsProvider: "custom", customDNSServer: "not a url")
        .validated(customDNSValidator: stubValidator)
}
expectShareableError("wrong-typed field rejected") {
    try ShareableConfig.decode("{\"version\":1,\"ttl\":\"high\"}", customDNSValidator: stubValidator)
}
expectShareableError("TLS record count above range rejected") {
    try makeConfig(tlsRecordCount: 5).validated(customDNSValidator: stubValidator)
}
expectShareableError("initial wait below range rejected") {
    try makeConfig(initialWaitMs: 9).validated(customDNSValidator: stubValidator)
}
expectShareableError("initial wait above range rejected") {
    try makeConfig(initialWaitMs: 1001).validated(customDNSValidator: stubValidator)
}
expectShareableError("pad target above range rejected") {
    try makeConfig(padTarget: 2049).validated(customDNSValidator: stubValidator)
}
expectShareableError("PAC bypass control character rejected") {
    try makeConfig(pacBypass: "a\tb.example").validated(customDNSValidator: stubValidator)
}

print("")
print("\(passedCount) passed, \(failedCount) failed")
exit(failedCount == 0 ? 0 : 1)
