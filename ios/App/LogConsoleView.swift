import SwiftUI
import UIKit

/// Collapsible, monospaced log console backed by identifiable monotonic entries
/// capped by LogStore and CoreBridge.
struct LogConsoleView: View {
    let entries: [LogEntry]
    var onClear: (() -> Void)? = nil

    @State private var copiedAll = false
    @State private var copyToken = UUID()

    var body: some View {
        VStack(spacing: 0) {
            HStack(spacing: 12) {
                Text("LOG")
                    .font(.caption2.bold())
                    .foregroundStyle(.secondary)

                Spacer()

                Button {
                    let text = entries.map(\.formattedLine).joined(separator: "\n")
                    UIPasteboard.general.string = text
                    Haptics.impact(.light)
                    let token = UUID()
                    copyToken = token
                    copiedAll = true
                    Task { @MainActor in
                        try? await Task.sleep(nanoseconds: 1_500_000_000)
                        if copyToken == token {
                            copiedAll = false
                        }
                    }
                } label: {
                    Label(
                        copiedAll ? String(localized: "Copied") : String(localized: "Copy"),
                        systemImage: copiedAll ? "checkmark.circle.fill" : "doc.on.doc"
                    )
                    .font(.caption)
                    .foregroundStyle(copiedAll ? Color.green : Color.accentColor)
                }
                .buttonStyle(.borderless)
                .disabled(entries.isEmpty)

                Button("Clear") {
                    Haptics.impact(.light)
                    onClear?()
                }
                .font(.caption)
                .buttonStyle(.borderless)
                .disabled(entries.isEmpty)
            }
            .padding(.horizontal, 10)
            .padding(.vertical, 6)

            Divider()

            ScrollViewReader { proxy in
                ScrollView {
                    if entries.isEmpty {
                        Text("No log lines yet.")
                            .font(.caption)
                            .foregroundStyle(.secondary)
                            .frame(maxWidth: .infinity, alignment: .leading)
                            .padding(10)
                    } else {
                        LazyVStack(alignment: .leading, spacing: 3) {
                            ForEach(entries) { entry in
                                Text(entry.formattedLine)
                                    .font(.system(.caption2, design: .monospaced))
                                    .foregroundStyle(color(for: entry.level))
                                    .textSelection(.enabled)
                                    .frame(maxWidth: .infinity, alignment: .leading)
                                    .id(entry.id)
                            }
                        }
                        .padding(10)
                    }
                }
                .onAppear {
                    if let lastID = entries.last?.id {
                        proxy.scrollTo(lastID, anchor: .bottom)
                    }
                }
                .onChangeCompat(of: entries.last?.id) { lastID in
                    guard let lastID else { return }
                    proxy.scrollTo(lastID, anchor: .bottom)
                }
            }
        }
        .background(Color(uiColor: .secondarySystemBackground))
        .clipShape(RoundedRectangle(cornerRadius: 10, style: .continuous))
    }

    private func color(for level: LogEntry.Level) -> Color {
        switch level {
        case .error:
            return .red
        case .warn:
            return .orange
        case .debug, .trace:
            return .secondary
        case .info:
            return .primary
        }
    }
}
