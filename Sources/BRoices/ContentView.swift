import Combine
import BRoicesCore
import SwiftUI

/// Transient view state for `ContentView` (clear-chain confirmation).
final class ContentViewState: ObservableObject {
    @Published var showClearConfirmation = false
}

/// Root layout: library sidebar on the left, rack + master strip on the right.
struct ContentView: View {
    @ObservedObject var model: AppModel
    @StateObject private var state = ContentViewState()

    var body: some View {
        HStack(spacing: 0) {
            LibrarySidebar(model: model)
                .frame(width: 298)
            Rectangle().fill(Theme.hairline).frame(width: 1)
            VStack(spacing: 0) {
                RackHeader(model: model) { state.showClearConfirmation = true }
                Rectangle().fill(Theme.hairline).frame(height: 1)
                ZStack(alignment: .top) {
                    RackView(model: model)
                    if let toast = model.toast {
                        ToastView(toast: toast)
                            .padding(.top, 12)
                            .padding(.horizontal, 24)
                            .transition(.move(edge: .top).combined(with: .opacity))
                            .id(toast.id)
                    }
                }
                .frame(maxWidth: .infinity, maxHeight: .infinity)
                Rectangle().fill(Theme.hairline).frame(height: 1)
                MasterStrip(model: model)
            }
            .background(Theme.background)
        }
        .background(Theme.background)
        .preferredColorScheme(.dark)
        .confirmationDialog("Kosongkan semua plugin dari rantai efek?", isPresented: $state.showClearConfirmation, titleVisibility: .visible) {
            Button("Kosongkan", role: .destructive) { model.clearRack() }
            Button("Batal", role: .cancel) {}
        } message: {
            Text("Semua plugin akan dilepas dari rantai. Pengaturan di dalam plugin tidak ikut dihapus.")
        }
    }
}

// MARK: - Header

struct RackHeader: View {
    @ObservedObject var model: AppModel
    let onClear: () -> Void

    var body: some View {
        HStack(spacing: 12) {
            VStack(alignment: .leading, spacing: 2) {
                Text("Rantai Efek")
                    .font(.system(size: 19, weight: .bold))
                    .foregroundStyle(Theme.textPrimary)
                Text(subtitle)
                    .font(.system(size: 11))
                    .foregroundStyle(Theme.textSecondary)
                    .lineLimit(1)
            }
            Spacer(minLength: 12)

            if let error = model.audioError {
                HStack(spacing: 8) {
                    Image(systemName: "exclamationmark.triangle.fill")
                        .font(.system(size: 11))
                        .foregroundStyle(Theme.danger)
                    Text("Audio gagal dimulai")
                        .font(.system(size: 11.5, weight: .medium))
                        .foregroundStyle(Theme.textSecondary)
                        .help(error)
                    SoftButton(title: "Coba Lagi", tint: Theme.textPrimary) { model.retryAudio() }
                }
                .padding(.leading, 10)
                .padding(.trailing, 4)
                .frame(height: 32)
                .background(RoundedRectangle(cornerRadius: 9, style: .continuous).fill(Theme.danger.opacity(0.1)))
                .overlay(RoundedRectangle(cornerRadius: 9, style: .continuous).strokeBorder(Theme.danger.opacity(0.3), lineWidth: 0.8))
            } else if model.audioRunning {
                HStack(spacing: 7) {
                    Circle().fill(Theme.green).frame(width: 6, height: 6)
                    Text(engineText)
                        .font(.system(size: 11, weight: .medium))
                        .foregroundStyle(Theme.textSecondary)
                        .lineLimit(1)
                }
                .padding(.horizontal, 10)
                .frame(height: 28)
                .background(Capsule().fill(Color.white.opacity(0.045)))
                .overlay(Capsule().strokeBorder(Color.white.opacity(0.07), lineWidth: 0.5))
                .help("Mikrofon: \(model.deviceName)")

                Text(String(format: "%.1f%% CPU", model.cpuLoad * 100))
                    .numeric(10.5)
                    .foregroundStyle(model.cpuLoad > 0.7 ? Theme.amber : Theme.textSecondary)
                    .padding(.horizontal, 9)
                    .frame(height: 28)
                    .background(Capsule().fill(Color.white.opacity(0.045)))
                    .overlay(Capsule().strokeBorder(Color.white.opacity(0.07), lineWidth: 0.5))
            }

            if !model.slots.isEmpty {
                SoftButton(title: "Kosongkan", symbol: "trash", tint: Theme.textSecondary, action: onClear)
            }
        }
        .padding(.horizontal, 20)
        .padding(.vertical, 12)
        .background(Theme.background)
    }

    private var subtitle: String {
        if model.slots.isEmpty {
            return "Belum ada efek — tambahkan dari Library di kiri"
        }
        let count = model.slots.count
        let active = model.slots.filter { !$0.bypassed }.count
        return "\(count) efek dalam rantai · \(active) aktif · diproses dari atas ke bawah"
    }

    private var engineText: String {
        var parts: [String] = []
        if !model.deviceName.isEmpty { parts.append(model.deviceName) }
        if model.sampleRate > 0 { parts.append("\(Int(model.sampleRate.rounded())) Hz") }
        return parts.isEmpty ? "Audio aktif" : parts.joined(separator: " · ")
    }
}

// MARK: - Toast

struct ToastView: View {
    let toast: Toast

    var body: some View {
        HStack(spacing: 8) {
            Image(systemName: toast.symbol)
                .font(.system(size: 12, weight: .semibold))
                .foregroundStyle(toast.tint)
            Text(toast.message)
                .font(.system(size: 12, weight: .medium))
                .foregroundStyle(Theme.textPrimary)
                .lineLimit(2)
                .fixedSize(horizontal: false, vertical: true)
        }
        .padding(.horizontal, 14)
        .padding(.vertical, 9)
        .background(RoundedRectangle(cornerRadius: 11, style: .continuous).fill(Theme.cardRaised))
        .overlay(RoundedRectangle(cornerRadius: 11, style: .continuous).strokeBorder(toast.tint.opacity(0.4), lineWidth: 0.8))
        .shadow(color: .black.opacity(0.5), radius: 16, y: 6)
    }
}
