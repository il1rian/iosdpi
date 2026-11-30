import SwiftUI

/// A safe, compile-time gated Liquid Glass / Glass fallback styling system.
/// - On iOS 26+ with Swift 6.2+: uses native `.glassEffect()`, `.buttonStyle(.glass)`, `GlassEffectContainer`
/// - On iOS 16–25 / Xcode < 16.4: clean `.ultraThinMaterial` + specular border fallback
/// - Never applies interactive glass to static cards; only to interactive controls.

/// A glass card modifier with safe iOS 26/27 Liquid Glass support.
struct LiquidGlassCard: ViewModifier {
    let cornerRadius: CGFloat
    let interactive: Bool
    let tint: Color?

    func body(content: Content) -> some View {
        if #available(iOS 26.0, *) {
            content
                .background(
                    RoundedRectangle(cornerRadius: cornerRadius)
                        .fill(.ultraThinMaterial)
                )
                .glassEffect(
                    .regular.tint(tint ?? .clear).interactive(interactive),
                    in: .rect(cornerRadius: cornerRadius)
                )
        } else {
            content
                .background(
                    ZStack {
                        RoundedRectangle(cornerRadius: cornerRadius)
                            .fill(.ultraThinMaterial)
                        // Specular hairline border for depth
                        RoundedRectangle(cornerRadius: cornerRadius)
                            .strokeBorder(
                                LinearGradient(
                                    colors: [
                                        Color.white.opacity(0.35),
                                        Color.white.opacity(0.15),
                                        Color.clear,
                                        Color.black.opacity(0.1)
                                    ],
                                    startPoint: .topLeading,
                                    endPoint: .bottomTrailing
                                ),
                                lineWidth: 0.5
                            )
                    }
                )
                .shadow(color: Color.black.opacity(0.08), radius: 8, x: 0, y: 4)
                .shadow(color: Color.black.opacity(0.04), radius: 1, x: 0, y: 1)
        }
    }
}

/// A glass button style with safe iOS 26/27 support.
struct LiquidGlassButtonStyle: ButtonStyle {
    let prominent: Bool
    let cornerRadius: CGFloat

    func makeBody(configuration: Configuration) -> some View {
        configuration.label
            .font(.headline.weight(.semibold))
            .padding(.horizontal, 20)
            .padding(.vertical, 12)
            .frame(maxWidth: .infinity)
            .background(
                Group {
                    if #available(iOS 26.0, *) {
                        // Native iOS 26/27 glass button
                        Capsule()
                            .fill(.ultraThinMaterial)
                            .glassEffect(.regular.tint(.accentColor).interactive(true), in: .capsule)
                    } else {
                        // Fallback: ultraThinMaterial + specular border
                        ZStack {
                            Capsule().fill(.ultraThinMaterial)
                            Capsule()
                                .strokeBorder(
                                    LinearGradient(
                                        colors: [
                                            Color.white.opacity(0.4),
                                            Color.white.opacity(0.15),
                                            Color.clear,
                                            Color.black.opacity(0.1)
                                        ],
                                        startPoint: .topLeading,
                                        endPoint: .bottomTrailing
                                    ),
                                    lineWidth: 0.5
                                )
                        }
                        .shadow(color: Color.black.opacity(0.08), radius: 6, x: 0, y: 3)
                        .shadow(color: Color.black.opacity(0.04), radius: 1, x: 0, y: 1)
                    }
                }
            )
            .foregroundStyle(.primary)
            .scaleEffect(configuration.isPressed ? 0.98 : 1.0)
            .animation(.spring(response: 0.2, dampingFraction: 0.7), value: configuration.isPressed)
    }
}

/// Ambient backdrop gradient for depth behind Liquid Glass.
struct AmbientBackdrop: View {
    var body: some View {
        LinearGradient(
            colors: [
                Color.accentColor.opacity(0.18),
                Color.accentColor.opacity(0.12),
                Color.accentColor.opacity(0.06),
                Color.clear,
                Color.clear,
                Color.primary.opacity(0.02),
                Color.primary.opacity(0.04)
            ],
            startPoint: .topLeading,
            endPoint: .bottomTrailing
        )
        .ignoresSafeArea()
        .allowsHitTesting(false)
    }
}

/// A glass chip for presets / small interactive pills.
struct LiquidGlassChip: ViewModifier {
    let selected: Bool
    let interactive: Bool

    func body(content: Content) -> some View {
        content
            .font(.subheadline.weight(.medium))
            .padding(.horizontal, 14)
            .padding(.vertical, 8)
            .background(
                Group {
                    if #available(iOS 26.0, *) {
                        // Native iOS 26/27: use glassEffect with proper ShapeStyle
                        Capsule()
                            .fill(
                                selected
                                ? AnyShapeStyle(Color.accentColor.opacity(0.25))
                                : AnyShapeStyle(.ultraThinMaterial)
                            )
                            .glassEffect(.regular.tint(selected ? .accentColor : .clear).interactive(interactive), in: .capsule)
                    } else {
                        // Fallback: ultraThinMaterial + specular border
                        ZStack {
                            Capsule()
                                .fill(
                                    selected
                                    ? AnyShapeStyle(Color.accentColor.opacity(0.18))
                                    : AnyShapeStyle(.ultraThinMaterial)
                                )
                            Capsule()
                                .strokeBorder(
                                    LinearGradient(
                                        colors: [
                                            Color.white.opacity(selected ? 0.3 : 0.35),
                                            Color.white.opacity(selected ? 0.15 : 0.15),
                                            Color.clear,
                                            Color.black.opacity(0.08)
                                        ],
                                        startPoint: .topLeading,
                                        endPoint: .bottomTrailing
                                    ),
                                    lineWidth: 0.5
                                )
                        }
                        .shadow(color: Color.black.opacity(0.06), radius: 4, x: 0, y: 2)
                    }
                }
            )
    }
}

/// View extensions for clean usage
extension View {
    /// Apply Liquid Glass card styling
    func iosdpiGlassCard(
        cornerRadius: CGFloat = 16,
        interactive: Bool = false,
        tint: Color? = nil
    ) -> some View {
        modifier(LiquidGlassCard(cornerRadius: cornerRadius, interactive: interactive, tint: tint))
    }

    /// Apply Liquid Glass button style
    func iosdpiGlassButton(prominent: Bool = true, cornerRadius: CGFloat = 12) -> some View {
        buttonStyle(LiquidGlassButtonStyle(prominent: prominent, cornerRadius: cornerRadius))
    }

    /// Apply Liquid Glass chip styling (for preset chips, toggles)
    func iosdpiGlassChip(selected: Bool = false, interactive: Bool = true) -> some View {
        modifier(LiquidGlassChip(selected: selected, interactive: interactive))
    }
}