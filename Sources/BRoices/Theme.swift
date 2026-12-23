import AppKit
import Combine
import SwiftUI

/// Hover flag kept in an observable reference type. `@State` is a macro on
/// recent SDKs and the macro plugin does not ship with the Command Line Tools,
/// while `@StateObject` is a plain property wrapper and works everywhere.
final class HoverState: ObservableObject {
    @Published var hovering = false
}

/// Central palette + small reusable styles for the dark BRoices UI.
enum Theme {
    static let background = Color(hex: 0x0D0F16)
    static let sidebar = Color(hex: 0x11141D)
    static let panel = Color(hex: 0x141824)
    static let card = Color(hex: 0x1A1F2E)
    static let cardRaised = Color(hex: 0x212739)
    static let cardBorder = Color(hex: 0x2B3348)
    static let hairline = Color(hex: 0x232A3B)

    static let accent = Color(hex: 0x8B7BFF)
    static let accentSoft = Color(hex: 0x8B7BFF).opacity(0.16)
    static let teal = Color(hex: 0x4ED6C8)
    static let amber = Color(hex: 0xFFB454)
    static let danger = Color(hex: 0xFF6B6B)
    static let green = Color(hex: 0x55D68B)

    static let textPrimary = Color(hex: 0xF1F3F8)
    static let textSecondary = Color(hex: 0x9AA5BC)
    static let textTertiary = Color(hex: 0x66718A)

    static let meterLow = Color(hex: 0x4ED6C8)
    static let meterMid = Color(hex: 0xFFB454)
    static let meterHigh = Color(hex: 0xFF6B6B)
}

extension Color {
    init(hex: UInt32, alpha: Double = 1.0) {
        let r = Double((hex >> 16) & 0xFF) / 255.0
        let g = Double((hex >> 8) & 0xFF) / 255.0
        let b = Double(hex & 0xFF) / 255.0
        self.init(.sRGB, red: r, green: g, blue: b, opacity: alpha)
    }
}

// MARK: - Reusable small views

struct PillBadge: View {
    let text: String
    var color: Color = Theme.accent
    var filled: Bool = false

    var body: some View {
        Text(text)
            .font(.system(size: 9.5, weight: .semibold))
            .textCase(.uppercase)
            .kerning(0.4)
            .foregroundStyle(filled ? Color.black.opacity(0.8) : color)
            .padding(.horizontal, 6)
            .padding(.vertical, 2.5)
            .background(
                Capsule().fill(filled ? color : color.opacity(0.14))
            )
            .overlay(Capsule().strokeBorder(color.opacity(filled ? 0 : 0.28), lineWidth: 0.5))
            .fixedSize()
    }
}

/// Square icon button with a subtle background that reacts to hover.
struct IconActionButton: View {
    let symbol: String
    var help: String = ""
    var tint: Color = Theme.textSecondary
    var active: Bool = false
    var disabled: Bool = false
    let action: () -> Void
    @StateObject private var hover = HoverState()
    private var hovering: Bool { hover.hovering }

    var body: some View {
        Button(action: action) {
            Image(systemName: symbol)
                .font(.system(size: 12, weight: .semibold))
                .foregroundStyle(disabled ? Theme.textTertiary.opacity(0.5) : (active ? Color.black.opacity(0.82) : tint))
                .frame(width: 28, height: 28)
                .background(
                    RoundedRectangle(cornerRadius: 7, style: .continuous)
                        .fill(active ? (hovering ? tint : tint.opacity(0.92)) : (hovering && !disabled ? Color.white.opacity(0.08) : Color.white.opacity(0.035)))
                )
                .overlay(
                    RoundedRectangle(cornerRadius: 7, style: .continuous)
                        .strokeBorder(Color.white.opacity(active ? 0 : 0.07), lineWidth: 0.5)
                )
        }
        .buttonStyle(.plain)
        .disabled(disabled)
        .onHover { hover.hovering = $0 }
        .help(help)
    }
}

/// Compact rounded text button used for secondary actions ("Editor", "Pilih File…").
struct SoftButton: View {
    let title: String
    var symbol: String? = nil
    var tint: Color = Theme.textPrimary
    var prominent: Bool = false
    var disabled: Bool = false
    let action: () -> Void
    @StateObject private var hover = HoverState()
    private var hovering: Bool { hover.hovering }

    var body: some View {
        Button(action: action) {
            HStack(spacing: 5) {
                if let symbol {
                    Image(systemName: symbol).font(.system(size: 10.5, weight: .semibold))
                }
                Text(title).font(.system(size: 11.5, weight: .semibold))
            }
            .foregroundStyle(disabled ? Theme.textTertiary : (prominent ? Color.black.opacity(0.85) : tint))
            .padding(.horizontal, 10)
            .frame(height: 28)
            .background(
                RoundedRectangle(cornerRadius: 8, style: .continuous)
                    .fill(prominent ? Theme.accent.opacity(hovering ? 1.0 : 0.92)
                                    : Color.white.opacity(hovering && !disabled ? 0.11 : 0.06))
            )
            .overlay(
                RoundedRectangle(cornerRadius: 8, style: .continuous)
                    .strokeBorder(prominent ? Color.clear : Color.white.opacity(0.08), lineWidth: 0.5)
            )
        }
        .buttonStyle(.plain)
        .disabled(disabled)
        .onHover { hover.hovering = $0 }
    }
}

/// Section caption used above controls.
struct CaptionLabel: View {
    let text: String
    var body: some View {
        Text(text)
            .font(.system(size: 9.5, weight: .bold))
            .kerning(1.1)
            .foregroundStyle(Theme.textTertiary)
    }
}

/// Thin vertical separator for the master strip.
struct VDivider: View {
    var body: some View {
        Rectangle().fill(Theme.hairline).frame(width: 1).padding(.vertical, 4)
    }
}

extension View {
    /// Monospaced digits for numeric readouts so they don't jitter while updating.
    func numeric(_ size: CGFloat = 11, weight: Font.Weight = .medium) -> some View {
        self.font(.system(size: size, weight: weight, design: .monospaced))
    }
}
