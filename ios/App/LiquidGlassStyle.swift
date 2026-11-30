import SwiftUI

/// A safe, compile-time gated Liquid Glass / Glass fallback styling system.
/// - On iOS 26+ with Swift 6.2+: uses native `.glassEffect()`, `.buttonStyle(.glass)`, `GlassEffectContainer`
/// - On iOS 16–25 / Xcode < 16.4: clean native system backgrounds + subtle borders
/// - Only applies Liquid Glass to the floating control bar (never on content cards)

/// Floating bottom control bar with native Liquid Glass
struct FloatingControlBar: View {
    let isRunning: Bool
    let onStart: () -> Void
    let onStop: () -> Void
    let onStrategyTest: () -> Void
    let onSetupGuide: () -> Void
    let isTransitioning: Bool

    var body: some View {
        if #available(iOS 26.0, *) {
            // Native iOS 26/27 Liquid Glass floating bar
            GlassEffectContainer(spacing: 10) {
                HStack(spacing: 10) {
                    // Start/Stop button - prominent glass
                    Button(action: isRunning ? onStop : onStart) {
                        Label(isRunning ? "Stop" : "Start",
                              systemImage: isRunning ? "stop.fill" : "play.fill")
                            .font(.headline.weight(.semibold))
                            .frame(maxWidth: .infinity)
                            .padding(.vertical, 14)
                            .lineLimit(1)
                }
                .buttonStyle(.glassProminent)
                .tint(isRunning ? .red : .accentColor)
                .disabled(isRunning ? false : false)

                // Quick action buttons - regular glass
                Button(action: onStrategyTest) {
                    Label("Test", systemImage: "checkmark.seal")
                        .font(.subheadline.weight(.semibold))
                        .lineLimit(1)
                }
                .buttonStyle(.glass)
                .controlSize(.large)

                Button(action: onSetupGuide) {
                    Label("Guide", systemImage: "wifi")
                        .font(.subheadline.weight(.semibold))
                        .lineLimit(1)
                }
                .buttonStyle(.glass)
            }
            .padding(.horizontal, 16)
            .padding(.vertical, 10)
        } else {
            // Fallback for iOS 16-25
            HStack(spacing: 12) {
                Button(action: isRunning ? onStop : onStart) {
                    Label(isRunning ? "Stop" : "Start",
                          systemImage: isRunning ? "stop.fill" : "play.fill")
                        .font(.headline.weight(.semibold))
                        .frame(maxWidth: .infinity)
                        .padding(.vertical, 14)
                }
                .buttonStyle(.borderedProminent)
                .tint(isRunning ? .red : .accentColor)
                .controlSize(.large)

                Button(action: onStrategyTest) {
                    Label("Test", systemImage: "checkmark.seal")
                        .font(.subheadline.weight(.semibold))
                        .padding(.horizontal, 16)
                        .padding(.vertical, 10)
                        .lineLimit(1)
                        .fixedSize(horizontal: true, vertical: false)
                }
                .buttonStyle(.bordered)
                .tint(.accentColor)

                Button(action: onSetupGuide) {
                    Label("Guide", systemImage: "wifi")
                        .font(.subheadline.weight(.semibold))
                        .padding(.horizontal, 16)
                        .padding(.vertical, 10)
                        .lineLimit(1)
                        .fixedSize(horizontal: true, vertical: false)
                }
                .buttonStyle(.bordered)
                .tint(.accentColor)
            }
            .padding(.horizontal, 20)
            .padding(.vertical, 12)
            .background(
                Color(.systemBackground)
                    .shadow(color: Color.black.opacity(0.15), radius: 20, x: 0, y: -8)
                    .shadow(color: Color.black.opacity(0.05), radius: 2, x: 0, y: -1)
            )
        }
    }
}