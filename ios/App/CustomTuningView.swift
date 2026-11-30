import SwiftUI
import UIKit

/// Draft-based editor: every control edits local state, Save copies it into
/// AppModel, Cancel leaves the model untouched (except for the preset marker).
struct CustomTuningView: View {
    @ObservedObject var model: AppModel
    @Environment(\.dismiss) private var dismiss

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
    @State private var dnsServer: String
    @State private var pacBypass: String
    @State private var httpPortText: String
    @State private var socksPortText: String
    @State private var pacPortText: String
    @State private var errorText: String?
    @State private var originalPreset: Preset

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
        _dnsServer = State(initialValue: model.dnsServer)
        _pacBypass = State(initialValue: model.pacBypass)
        _httpPortText = State(initialValue: "\(model.httpPort)")
        _socksPortText = State(initialValue: "\(model.socksPort)")
        _pacPortText = State(initialValue: "\(model.pacPort)")
        _errorText = State(initialValue: nil)
        _originalPreset = State(initialValue: model.selectedPreset)
    }

    var body: some View {
        NavigationStack {
            Form {
                Section {
                    Stepper("TTL: \(ttl)", value: $ttl, in: 1...6)
                    Stepper("TTL delay: \(ttlDelayMs) ms", value: $ttlDelayMs, in: 1...20)
                    Stepper("Chunk delay: \(chunkDelayMs) ms", value: $chunkDelayMs, in: 0...10)
                    Stepper("TCP split count: \(tcpSplitCount)", value: $tcpSplitCount, in: 2...12)
                    Stepper("TLS record count: \(tlsRecordCount)", value: $tlsRecordCount, in: 2...4)
                    Stepper("Initial wait: \(initialWaitMs) ms", value: $initialWaitMs, in: 0...1000, step: 10)
                } header: {
                    Text("Split tuning")
                } footer: {
                    Text("TCP split count is clamped by the core to \(12) chunks. TLS record count splits the ClientHello into 2–4 valid records.")
                }

                Section {
                    VStack(alignment: .leading, spacing: 4) {
                        Text(splitOffset == 0 ? "Split offset: auto (SNI midpoint)" : "Split offset: \(splitOffset)")
                            .font(.subheadline)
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

                Section("Features") {
                    Toggle("TLS ClientHello padding", isOn: $padEnabled)
                    Toggle("Fast retransmit tail", isOn: $fastRetransmit)
                    Toggle("HTTP Host mixed case", isOn: $httpHostMixCase)
                    Toggle("HTTP Host extra space", isOn: $httpHostMixSpace)
                    Toggle("Inject MSG_OOB byte", isOn: $oobInject)
                    Toggle("Verbose logging", isOn: $verbose)
                }

                Section {
                    TextField("208.67.222.222:5353", text: $dnsServer)
                        .textInputAutocapitalization(.never)
                        .autocorrectionDisabled()
                        .keyboardType(.numbersAndPunctuation)
                } header: {
                    Text("DNS server")
                } footer: {
                    Text("Leave empty to use the system resolver. Use ip or ip:port, for example 208.67.222.222:5353.")
                }

                Section {
                    TextField("localhost,127.0.0.1", text: $pacBypass)
                        .textInputAutocapitalization(.never)
                        .autocorrectionDisabled()
                } header: {
                    Text("PAC bypass list")
                } footer: {
                    Text("Comma-separated domain suffixes that should go DIRECT instead of through the proxy.")
                }

                Section {
                    HStack {
                        Text("HTTP")
                        Spacer()
                        TextField("8080", text: $httpPortText)
                            .keyboardType(.numberPad)
                            .multilineTextAlignment(.trailing)
                            .frame(maxWidth: 110)
                    }
                    HStack {
                        Text("SOCKS5")
                        Spacer()
                        TextField("10808", text: $socksPortText)
                            .keyboardType(.numberPad)
                            .multilineTextAlignment(.trailing)
                            .frame(maxWidth: 110)
                    }
                    HStack {
                        Text("PAC")
                        Spacer()
                        TextField("8081", text: $pacPortText)
                            .keyboardType(.numberPad)
                            .multilineTextAlignment(.trailing)
                            .frame(maxWidth: 110)
                    }
                } header: {
                    Text("Listener ports")
                } footer: {
                    Text("1024–65535, all different. Saving while the engine is running restarts it so the new listeners bind.")
                }

                if let errorText = errorText {
                    Section {
                        Text(errorText)
                            .font(.footnote)
                            .foregroundColor(.red)
                    }
                }

                Section {
                    Text("Any edit marks the preset as Custom. Save applies the tuning (and restarts the engine if it is running); Cancel discards the draft and restores the previous preset.")
                        .font(.footnote)
                        .foregroundColor(.secondary)
                }
            }
            .navigationTitle("Custom tuning")
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .cancellationAction) {
                    Button("Cancel") {
                        model.selectedPreset = originalPreset
                        dismiss()
                    }
                }
                ToolbarItem(placement: .confirmationAction) {
                    Button("Save") {
                        save()
                    }
                }
            }
            .onChange(of: draftSignature) { _ in
                if model.selectedPreset != .custom {
                    model.selectedPreset = .custom
                }
            }
        }
    }

    private var draftSignature: String {
        [
            "\(ttl)", "\(ttlDelayMs)", "\(chunkDelayMs)", "\(tcpSplitCount)",
            "\(tlsRecordCount)", "\(splitOffset)", "\(initialWaitMs)", "\(padTarget)",
            "\(padEnabled)", "\(fastRetransmit)", "\(httpHostMixCase)",
            "\(httpHostMixSpace)", "\(oobInject)", "\(verbose)",
            dnsServer, pacBypass, httpPortText, socksPortText, pacPortText
        ].joined(separator: "|")
    }

    private func save() {
        errorText = nil
        guard let http = UInt16(httpPortText.trimmingCharacters(in: .whitespaces)),
              http >= 1024 else {
            errorText = "HTTP port must be a number between 1024 and 65535."
            return
        }
        guard let socks = UInt16(socksPortText.trimmingCharacters(in: .whitespaces)),
              socks >= 1024 else {
            errorText = "SOCKS5 port must be a number between 1024 and 65535."
            return
        }
        guard let pac = UInt16(pacPortText.trimmingCharacters(in: .whitespaces)),
              pac >= 1024 else {
            errorText = "PAC port must be a number between 1024 and 65535."
            return
        }
        guard Set([http, socks, pac]).count == 3 else {
            errorText = "HTTP, SOCKS5 and PAC ports must all be different."
            return
        }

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
        model.dnsServer = dnsServer.trimmingCharacters(in: .whitespaces)
        model.pacBypass = pacBypass.trimmingCharacters(in: .whitespaces)
        model.httpPort = http
        model.socksPort = socks
        model.pacPort = pac
        model.commitCustomTuning()
        dismiss()
    }
}
