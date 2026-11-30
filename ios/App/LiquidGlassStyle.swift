import SwiftUI

/// Floating bottom control bar with native Liquid Glass (iOS 26/27) and clean fallback (iOS 16–25).
struct FloatingControlBar: View {
    let isRunning: Bool
    let onStart: () -> Void
    let onStop: () -> Void
    let onStrategyTest: () -> Void
    let onSetupGuide: () -> Void
    let isTransitioning: Bool

    var body: some View {
        if #available(iOS 26.0, *) {
            GlassEffectContainer(spacing: 10) {
                HStack(spacing: 10) {
                    Button(action: isRunning ? onStop : onStart) {
                        Label(
                            isRunning ? "Stop" : "Start",
                            systemImage: isRunning ? "stop.fill" : "play.fill"
                        )
                        .font(.headline.weight(.semibold))
                        .lineLimit(1)
                        .frame(maxWidth: .infinity)
                    }
                    .buttonStyle(.glassProminent)
                    .controlSize(.large)
                    .tint(isRunning ? .red : .accentColor)
                    .disabled(isTransitioning)

                    Button(action: onStrategyTest) {
                        Label("Test", systemImage: "checkmark.seal")
                            .font(.subheadline.weight(.semibold))
                            .lineLimit(1)
                            .fixedSize(horizontal: true, vertical: false)
                    }
                    .buttonStyle(.glass)
                    .controlSize(.large)

                    Button(action: onSetupGuide) {
                        Label("Guide", systemImage: "wifi")
                            .font(.subheadline.weight(.semibold))
                            .lineLimit(1)
                            .fixedSize(horizontal: true, vertical: false)
                    }
                    .buttonStyle(.glass)
                    .controlSize(.large)
                }
            }
            .padding(.horizontal, 16)
            .padding(.vertical, 8)
        } else {
            HStack(spacing: 10) {
                Button(action: isRunning ? onStop : onStart) {
                    Label(
                        isRunning ? "Stop" : "Start",
                        systemImage: isRunning ? "stop.fill" : "play.fill"
                    )
                    .font(.headline.weight(.semibold))
                    .lineLimit(1)
                    .frame(maxWidth: .infinity)
                }
                .buttonStyle(.borderedProminent)
                .controlSize(.large)
                .tint(isRunning ? .red : .accentColor)
                .disabled(isTransitioning)

                Button(action: onStrategyTest) {
                    Label("Test", systemImage: "checkmark.seal")
                        .font(.subheadline.weight(.semibold))
                        .lineLimit(1)
                        .fixedSize(horizontal: true, vertical: false)
                }
                .buttonStyle(.bordered)
                .controlSize(.large)

                Button(action: onSetupGuide) {
                    Label("Guide", systemImage: "wifi")
                        .font(.subheadline.weight(.semibold))
                        .lineLimit(1)
                        .fixedSize(horizontal: true, vertical: false)
                }
                .buttonStyle(.bordered)
                .controlSize(.large)
            }
            .padding(.horizontal, 16)
            .padding(.vertical, 10)
            .background(.ultraThinMaterial)
        }
    }
}