import SwiftUI

/// A safe, compile-time gated Liquid Glass / Glass fallback styling system.
/// - On iOS 26+ with Swift 6.2+: uses native `.glassEffect()`, `.buttonStyle(.glass)`, `GlassEffectContainer`
/// - On iOS 16–25 / Xcode < 16.4: clean native system backgrounds + subtle borders
/// - Only applies Liquid Glass to the floating control bar (never on content cards)

/// A clean card modifier - native backgrounds, no glass on content cards.
struct CleanCard: ViewModifier {
    let cornerRadius: CGFloat

    func body(content: Content) -> some View {
        if #available(iOS 26.0, *) {
            content
                .background(
                    RoundedRectangle(cornerRadius: cornerRadius)
                        .fill(Color(.secondarySystemGroupedBackground))
                )
                .clipShape(RoundedRectangle(cornerRadius: cornerRadius))
        } else {
            content
                .background(
                    RoundedRectangle(cornerRadius: cornerRadius)
                        .fill(Color(.secondarySystemGroupedBackground))
                )
                .clipShape(RoundedRectangle(cornerRadius: cornerRadius))
        }
    }
}

/// A native button style - uses native .glass on iOS 26+, clean fallback otherwise.
struct NativeGlassButtonStyle: ButtonStyle {
    let prominent: Bool
    let tint: Color?

    init(prominent: Bool = true, tint: Color? = nil) {
        self.prominent = prominent
        self.tint = tint
    }

    func makeBody(configuration: Configuration) -> some View {
        configuration.label
            .font(.headline.weight(.semibold))
            .padding(.horizontal, 24)
            .padding(.vertical, 14)
            .frame(maxWidth: .infinity)
            .background(
                Group {
                    if #available(iOS 26.0, *) {
                        // Native iOS 26/27 glass button
                        Capsule()
                            .fill(.ultraThinMaterial)
                            .glassEffect(.regular.tint(tint ?? .accentColor).interactive(true), in: .capsule)
                    } else {
                        // Clean fallback
                        Capsule()
                            .fill(Color(.tertiarySystemGroupedBackground))
                            .overlay(
                                Capsule().strokeBorder(
                                    LinearGradient(
                                        colors: [
                                            Color.white.opacity(0.3),
                                            Color.white.opacity(0.1),
                                            Color.clear,
                                            Color.black.opacity(0.08)
                                        ],
                                        startPoint: .topLeading,
                                        endPoint: .bottomTrailing
                                    ),
                                    lineWidth: 0.5
                                )
                            )
                            .shadow(color: Color.black.opacity(0.06), radius: 6, x: 0, y: 3)
                            .shadow(color: Color.black.opacity(0.03), radius: 1, x: 0, y: 1)
                    }
                }
            )
            .foregroundStyle(.primary)
            .scaleEffect(configuration.isPressed ? 0.98 : 1.0)
            .animation(.spring(response: 0.2, dampingFraction: 0.7), value: configuration.isPressed)
    }
}

/// Native chip style for presets / toggles
struct NativeChipStyle: ViewModifier {
    let selected: Bool
    let interactive: Bool

    func body(content: Content) -> some View {
        content
            .font(.subheadline.weight(.medium))
            .padding(.horizontal, 14)
            .padding(.vertical, 10)
            .background(
                Group {
                    if #available(iOS 26.0, *) {
                        Capsule()
                            .fill(
                                selected
                                ? AnyShapeStyle(Color.accentColor.opacity(0.25))
                                : AnyShapeStyle(.ultraThinMaterial)
                            )
                            .glassEffect(.regular.tint(selected ? .accentColor : .clear).interactive(interactive), in: .capsule)
                    } else {
                        Capsule()
                            .fill(selected ? Color.accentColor.opacity(0.15) : Color(.tertiarySystemGroupedBackground))
                            .overlay(
                                Capsule().strokeBorder(
                                    LinearGradient(
                                        colors: [
                                            Color.white.opacity(selected ? 0.3 : 0.25),
                                            Color.white.opacity(selected ? 0.1 : 0.1),
                                            Color.clear,
                                            Color.black.opacity(0.06)
                                        ],
                                        startPoint: .topLeading,
                                        endPoint: .bottomTrailing
                                    ),
                                    lineWidth: 0.5
                                )
                            )
                            .shadow(color: Color.black.opacity(0.05), radius: 3, x: 0, y: 1)
                    }
                }
            )
    }
}

/// View extensions for clean usage
extension View {
    /// Apply clean native card styling (no glass on content)
    func cleanCard(cornerRadius: CGFloat = 16) -> some View {
        modifier(CleanCard(cornerRadius: cornerRadius))
    }

    /// Apply native glass button style
    func nativeGlassButton(cornerRadius: CGFloat = 12, tint: Color? = nil) -> some View {
        buttonStyle(NativeGlassButtonStyle(tint: tint))
    }

    /// Apply native chip styling (for preset chips, toggles)
    func nativeChip(selected: Bool = false, interactive: Bool = true) -> some View {
        modifier(NativeChipStyle(selected: selected, interactive: interactive))
    }
}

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
            HStack(spacing: 12) {
                // Start/Stop button - prominent glass
                Button(action: isRunning ? onStop : onStart) {
                    Label(isRunning ? "Stop" : "Start",
                          systemImage: isRunning ? "stop.fill" : "play.fill")
                        .font(.headline.weight(.semibold))
                        .frame(maxWidth: .infinity)
                        .padding(.vertical, 14)
                }
                .buttonStyle(.glassProminent)
                .tint(isRunning ? .red : .accentColor)
                .disabled(isRunning ? false : false)

                // Quick action buttons - regular glass
                Button(action: onStrategyTest) {
                    Label("Test", systemImage: "checkmark.seal")
                        .font(.subheadline.weight(.semibold))
                        .padding(.horizontal, 16)
                        .padding(.vertical, 10)
                }
                .buttonStyle(.glass)
                .tint(.accentColor)

                Button(action: onSetupGuide) {
                    Label("Guide", systemImage: "wifi")
                        .font(.subheadline.weight(.semibold))
                        .padding(.horizontal, 16)
                        .padding(.vertical, 10)
                }
                .buttonStyle(.glass)
                .tint(.accentColor)
            }
            .padding(.horizontal, 20)
            .padding(.vertical, 12)
            .background(
                // Glass container for the whole bar
                GlassEffectContainer(spacing: 12) {
                    Rectangle()
                        .fill(.clear)
                }
            )
            .shadow(color: Color.black.opacity(0.15), radius: 20, x: 0, y: 8)
            .shadow(color: Color.black.opacity(0.05), radius: 2, x: 0, y: 1)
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
                }
                .buttonStyle(.bordered)
                .tint(.accentColor)

                Button(action: onSetupGuide) {
                    Label("Guide", systemImage: "wifi")
                        .font(.subheadline.weight(.semibold))
                        .padding(.horizontal, 16)
                        .padding(.vertical, 10)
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

/// Clean card for content sections
struct CleanCard: ViewModifier {
    let cornerRadius: CGFloat

    func body(content: Content) -> some View {
        content
            .background(
                RoundedRectangle(cornerRadius: cornerRadius)
                    .fill(Color(.secondarySystemGroupedBackground))
            )
            .clipShape(RoundedRectangle(cornerRadius: cornerRadius))
    }
}

/// Native chip for presets
struct NativeChipStyle: ViewModifier {
    let selected: Bool
    let interactive: Bool

    func body(content: Content) -> some View {
        content
            .font(.subheadline.weight(.medium))
            .padding(.horizontal, 14)
            .padding(.vertical, 10)
            .background(
                Group {
                    if #available(iOS 26.0, *) {
                        Capsule()
                            .fill(
                                selected
                                ? AnyShapeStyle(Color.accentColor.opacity(0.25))
                                : AnyShapeStyle(.ultraThinMaterial)
                            )
                            .glassEffect(.regular.tint(selected ? .accentColor : .clear).interactive(interactive), in: .capsule)
                    } else {
                        Capsule()
                            .fill(selected ? Color.accentColor.opacity(0.15) : Color(.tertiarySystemGroupedBackground))
                            .overlay(
                                Capsule().strokeBorder(
                                    LinearGradient(
                                        colors: [
                                            Color.white.opacity(selected ? 0.3 : 0.25),
                                            Color.white.opacity(selected ? 0.1 : 0.1),
                                            Color.clear,
                                            Color.black.opacity(0.06)
                                        ],
                                        startPoint: .topLeading,
                                        endPoint: .bottomTrailing
                                    ),
                                    lineWidth: 0.5
                                )
                            )
                            .shadow(color: Color.black.opacity(0.05), radius: 3, x: 0, y: 1)
                    }
                }
            )
    }
}

/// View extensions for clean usage
extension View {
    /// Apply clean native card styling (no glass on content)
    func cleanCard(cornerRadius: CGFloat = 16) -> some View {
        modifier(CleanCard(cornerRadius: cornerRadius))
    }

    /// Apply native glass button style
    func nativeGlassButton() -> some View {
        buttonStyle(NativeGlassButtonStyle())
    }

    /// Apply native chip styling (for preset chips, toggles)
    func nativeChip(selected: Bool = false, interactive: Bool = true) -> some View {
        modifier(NativeChipStyle(selected: selected, interactive: interactive))
    }
}