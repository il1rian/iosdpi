import SwiftUI
import UIKit

/// Lightweight UIKit haptics wrapper compatible with iOS 16.0+.
@MainActor
enum Haptics {
    private static let lightImpact = UIImpactFeedbackGenerator(style: .light)
    private static let mediumImpact = UIImpactFeedbackGenerator(style: .medium)
    private static let selectionFeedback = UISelectionFeedbackGenerator()
    private static let notificationFeedback = UINotificationFeedbackGenerator()

    static func impact(_ style: UIImpactFeedbackGenerator.FeedbackStyle = .light) {
        let generator: UIImpactFeedbackGenerator
        switch style {
        case .medium:
            generator = mediumImpact
        case .light:
            generator = lightImpact
        default:
            generator = UIImpactFeedbackGenerator(style: style)
        }
        generator.prepare()
        generator.impactOccurred()
    }

    static func selection() {
        selectionFeedback.prepare()
        selectionFeedback.selectionChanged()
    }

    static func notify(_ type: UINotificationFeedbackGenerator.FeedbackType) {
        notificationFeedback.prepare()
        notificationFeedback.notificationOccurred(type)
    }
}

extension View {
    @ViewBuilder
    func onChangeCompat<V: Equatable>(of value: V, perform action: @escaping (V) -> Void) -> some View {
        if #available(iOS 17.0, *) {
            onChange(of: value) { _, newValue in
                action(newValue)
            }
        } else {
            onChange(of: value, perform: action)
        }
    }
}

/// Shared copyable value row used across the main dashboard and Setup Guide.
struct CopyableValueRow: View {
    let title: String
    let value: String
    let subtitle: String?
    @Binding var copiedTitle: String?
    @State private var copyToken = UUID()

    init(title: String, value: String, subtitle: String? = nil, copiedTitle: Binding<String?>) {
        self.title = title
        self.value = value
        self.subtitle = subtitle
        self._copiedTitle = copiedTitle
    }

    private var isCopied: Bool {
        copiedTitle == title
    }

    var body: some View {
        HStack(spacing: 12) {
            VStack(alignment: .leading, spacing: 2) {
                Text(title)
                    .font(.caption)
                    .foregroundStyle(.secondary)
                Text(value)
                    .font(.system(.body, design: .monospaced))
                    .lineLimit(1)
                    .truncationMode(.middle)
                    .minimumScaleFactor(0.75)
                    .textSelection(.enabled)
                if let subtitle {
                    Text(subtitle)
                        .font(.caption2)
                        .foregroundStyle(.tertiary)
                }
            }

            Spacer(minLength: 8)

            Button {
                UIPasteboard.general.string = value
                Haptics.impact(.light)
                let token = UUID()
                copyToken = token
                withAnimation(.easeInOut(duration: 0.15)) {
                    copiedTitle = title
                }
                let targetTitle = title
                Task { @MainActor in
                    try? await Task.sleep(nanoseconds: 1_500_000_000)
                    if copyToken == token && copiedTitle == targetTitle {
                        withAnimation(.easeInOut(duration: 0.15)) {
                            copiedTitle = nil
                        }
                    }
                }
            } label: {
                Image(systemName: isCopied ? "checkmark.circle.fill" : "doc.on.doc")
                    .font(.body.weight(.medium))
                    .foregroundStyle(isCopied ? Color.green : Color.accentColor)
                    .frame(minWidth: 28, minHeight: 28)
                    .contentShape(Rectangle())
            }
            .buttonStyle(.borderless)
            .accessibilityLabel(isCopied ? String(localized: "\(title) copied") : String(localized: "Copy \(title)"))
        }
        .padding(.vertical, 2)
    }
}

/// Floating bottom control bar with native Liquid Glass (iOS 26/27) and clean fallback (iOS 16–25).
struct FloatingControlBar: View {
    let isRunning: Bool
    let isTransitioning: Bool
    let onStart: () -> Void
    let onStop: () -> Void
    let onStrategyTest: () -> Void
    let onSetupGuide: () -> Void

    @Environment(\.dynamicTypeSize) private var dynamicTypeSize

    var body: some View {
        if #available(iOS 26.0, *) {
            GlassEffectContainer(spacing: 10) {
                barContent(useGlass: true)
            }
            .padding(.horizontal, 16)
            .padding(.vertical, 8)
        } else {
            VStack(spacing: 0) {
                Divider()
                barContent(useGlass: false)
                    .padding(.horizontal, 16)
                    .padding(.vertical, 10)
            }
            .background(.ultraThinMaterial)
        }
    }

    @ViewBuilder
    private func barContent(useGlass: Bool) -> some View {
        HStack(spacing: 10) {
            primaryButton(useGlass: useGlass)
            secondaryButton(
                title: String(localized: "Test"),
                systemImage: "checkmark.seal",
                useGlass: useGlass,
                action: onStrategyTest
            )
            secondaryButton(
                title: String(localized: "Guide"),
                systemImage: "wifi",
                useGlass: useGlass,
                action: onSetupGuide
            )
        }
    }

    @ViewBuilder
    private func primaryButton(useGlass: Bool) -> some View {
        let button = Button(action: isRunning ? onStop : onStart) {
            HStack(spacing: 6) {
                if isTransitioning {
                    ProgressView()
                        .controlSize(.small)
                } else {
                    Image(systemName: isRunning ? "stop.fill" : "play.fill")
                }
                Text(primaryTitle)
                    .lineLimit(1)
                    .minimumScaleFactor(0.75)
            }
            .font(.headline.weight(.semibold))
            .frame(maxWidth: .infinity)
        }
        .controlSize(.large)
        .tint(isRunning ? .red : .accentColor)
        .disabled(isTransitioning)
        .accessibilityLabel(primaryTitle)

        if useGlass {
            if #available(iOS 26.0, *) {
                button.buttonStyle(.glassProminent)
            } else {
                button.buttonStyle(.borderedProminent)
            }
        } else {
            button.buttonStyle(.borderedProminent)
        }
    }

    @ViewBuilder
    private func secondaryButton(
        title: String,
        systemImage: String,
        useGlass: Bool,
        action: @escaping () -> Void
    ) -> some View {
        let button = Button(action: action) {
            Group {
                if dynamicTypeSize.isAccessibilitySize {
                    Image(systemName: systemImage)
                } else {
                    Label(title, systemImage: systemImage)
                }
            }
            .font(.subheadline.weight(.semibold))
            .lineLimit(1)
            .minimumScaleFactor(0.75)
            .fixedSize(horizontal: true, vertical: false)
        }
        .controlSize(.large)
        .accessibilityLabel(title)

        if useGlass {
            if #available(iOS 26.0, *) {
                button.buttonStyle(.glass)
            } else {
                button.buttonStyle(.bordered)
            }
        } else {
            button.buttonStyle(.bordered)
        }
    }

    private var primaryTitle: String {
        if isTransitioning {
            return isRunning ? String(localized: "Stopping…") : String(localized: "Starting…")
        }
        return isRunning ? String(localized: "Stop") : String(localized: "Start")
    }
}