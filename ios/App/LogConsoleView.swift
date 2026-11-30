import SwiftUI
import UIKit

/// Collapsible, monospaced log console. The backing arrays are capped at 500
/// lines by AppModel and CoreBridge, so the view can render them all.
struct LogConsoleView: View {
    let logs: [String]
    var onClear: (() -> Void)? = nil

    var body: some View {
        VStack(spacing: 0) {
            HStack {
                Text("LOG")
                    .font(.caption2.bold())
                    .foregroundColor(.secondary)
                Spacer()
                Button("Clear") {
                    onClear?()
                }
                .font(.caption)
                .disabled(logs.isEmpty)
            }
            .padding(.horizontal, 10)
            .padding(.vertical, 6)

            Divider()

            ScrollViewReader { proxy in
                ScrollView {
                    if logs.isEmpty {
                        Text("No log lines yet.")
                            .font(.caption)
                            .foregroundColor(.secondary)
                            .frame(maxWidth: .infinity, alignment: .leading)
                            .padding(10)
                    } else {
                        LazyVStack(alignment: .leading, spacing: 2) {
                            ForEach(logs.indices, id: \.self) { index in
                                Text(logs[index])
                                    .font(.system(.caption2, design: .monospaced))
                                    .foregroundColor(color(for: logs[index]))
                                    .textSelection(.enabled)
                                    .frame(maxWidth: .infinity, alignment: .leading)
                                    .id(index)
                            }
                        }
                        .padding(10)
                    }
                }
                .onChange(of: logs.count) { _ in
                    guard let last = logs.indices.last else { return }
                    withAnimation(.easeOut(duration: 0.15)) {
                        proxy.scrollTo(last, anchor: .bottom)
                    }
                }
            }
        }
        .background(Color(uiColor: .secondarySystemBackground))
        .clipShape(RoundedRectangle(cornerRadius: 10))
    }

    private func color(for line: String) -> Color {
        if line.contains("[ERROR]") { return .red }
        if line.contains("[WARN]") { return .orange }
        if line.contains("[DEBUG]") || line.contains("[TRACE]") { return .secondary }
        return .primary
    }
}
