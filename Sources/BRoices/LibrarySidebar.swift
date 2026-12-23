import BRoicesCore
import SwiftUI

/// Left column: searchable list of installed VST3 plugins.
struct LibrarySidebar: View {
    @ObservedObject var model: AppModel

    var body: some View {
        VStack(alignment: .leading, spacing: 0) {
            header
                .padding(.horizontal, 16)
                .padding(.top, 16)
                .padding(.bottom, 12)

            searchField
                .padding(.horizontal, 14)

            filterRow
                .padding(.horizontal, 14)
                .padding(.top, 10)
                .padding(.bottom, 10)

            Rectangle().fill(Theme.hairline).frame(height: 1)

            if model.filteredPlugins.isEmpty {
                emptyState
            } else {
                ScrollView {
                    LazyVStack(spacing: 2) {
                        ForEach(model.filteredPlugins) { info in
                            LibraryRow(
                                info: info,
                                inRack: model.slots.contains(where: { $0.info.id == info.id }),
                                add: { model.addPlugin(info) }
                            )
                        }
                    }
                    .padding(.horizontal, 8)
                    .padding(.vertical, 8)
                }
            }

            Rectangle().fill(Theme.hairline).frame(height: 1)
            footer
        }
        .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .top)
        .background(Theme.sidebar)
    }

    private var header: some View {
        HStack(alignment: .center, spacing: 8) {
            VStack(alignment: .leading, spacing: 2) {
                Text("Library Efek")
                    .font(.system(size: 18, weight: .bold))
                    .foregroundStyle(Theme.textPrimary)
                Text("VST3 · /Library & ~/Library")
                    .font(.system(size: 10.5))
                    .foregroundStyle(Theme.textTertiary)
            }
            Spacer()
            if model.isScanning {
                ProgressView()
                    .controlSize(.small)
                    .scaleEffect(0.72)
                    .frame(width: 24, height: 24)
            }
            IconActionButton(
                symbol: "arrow.triangle.2.circlepath",
                help: "Pindai ulang plugin VST3 (⌘R)",
                tint: Theme.accent,
                disabled: model.isScanning
            ) { model.rescan() }
        }
    }

    private var searchField: some View {
        HStack(spacing: 7) {
            Image(systemName: "magnifyingglass")
                .font(.system(size: 12, weight: .medium))
                .foregroundStyle(Theme.textTertiary)
            TextField("Cari plugin atau vendor…", text: $model.searchText)
                .textFieldStyle(.plain)
                .font(.system(size: 12.5))
                .foregroundStyle(Theme.textPrimary)
            if !model.searchText.isEmpty {
                Button { model.searchText = "" } label: {
                    Image(systemName: "xmark.circle.fill")
                        .font(.system(size: 12))
                        .foregroundStyle(Theme.textTertiary)
                }
                .buttonStyle(.plain)
                .help("Hapus pencarian")
            }
        }
        .padding(.horizontal, 10)
        .frame(height: 32)
        .background(RoundedRectangle(cornerRadius: 9, style: .continuous).fill(Theme.card))
        .overlay(RoundedRectangle(cornerRadius: 9, style: .continuous).strokeBorder(Theme.cardBorder, lineWidth: 0.8))
    }

    private var filterRow: some View {
        HStack(spacing: 6) {
            ForEach(LibraryFilter.allCases) { filter in
                FilterChip(title: filter.title, count: count(for: filter),
                           isOn: model.categoryFilter == filter) {
                    model.categoryFilter = filter
                }
            }
            Spacer(minLength: 0)
        }
    }

    private func count(for filter: LibraryFilter) -> Int {
        switch filter {
        case .all: return model.library.count
        case .instruments: return model.library.filter(\.isInstrument).count
        case .effects: return model.library.filter(\.isEffect).count
        }
    }

    @ViewBuilder
    private var emptyState: some View {
        VStack(spacing: 10) {
            Spacer()
            if model.library.isEmpty && model.isScanning {
                ProgressView().controlSize(.regular)
                Text("Memindai plugin VST3…")
                    .font(.system(size: 12.5, weight: .semibold))
                    .foregroundStyle(Theme.textPrimary)
                Text("Plugin dimuat di proses terpisah agar plugin yang bermasalah tidak menghentikan aplikasi.")
                    .font(.system(size: 11))
                    .foregroundStyle(Theme.textSecondary)
                    .multilineTextAlignment(.center)
                    .fixedSize(horizontal: false, vertical: true)
            } else if model.library.isEmpty {
                Image(systemName: "puzzlepiece.extension")
                    .font(.system(size: 26, weight: .light))
                    .foregroundStyle(Theme.textTertiary)
                Text("Belum ada plugin")
                    .font(.system(size: 12.5, weight: .semibold))
                    .foregroundStyle(Theme.textPrimary)
                Text("Pasang plugin VST3 di /Library/Audio/Plug-Ins/VST3 atau ~/Library/Audio/Plug-Ins/VST3, lalu pindai ulang.")
                    .font(.system(size: 11))
                    .foregroundStyle(Theme.textSecondary)
                    .multilineTextAlignment(.center)
                    .fixedSize(horizontal: false, vertical: true)
                SoftButton(title: "Pindai Ulang", symbol: "arrow.triangle.2.circlepath", prominent: true) { model.rescan() }
                    .padding(.top, 2)
                if !model.libraryErrors.isEmpty {
                    Text("\(model.libraryErrors.count) plugin gagal dimuat")
                        .font(.system(size: 10.5))
                        .foregroundStyle(Theme.amber)
                        .help(model.libraryErrors.map { "\(URL(fileURLWithPath: $0.path).lastPathComponent): \($0.message)" }.joined(separator: "\n"))
                }
            } else {
                Image(systemName: "magnifyingglass")
                    .font(.system(size: 24, weight: .light))
                    .foregroundStyle(Theme.textTertiary)
                Text("Tidak ada yang cocok")
                    .font(.system(size: 12.5, weight: .semibold))
                    .foregroundStyle(Theme.textPrimary)
                Text("Coba kata kunci lain atau ganti filter kategori.")
                    .font(.system(size: 11))
                    .foregroundStyle(Theme.textSecondary)
                    .multilineTextAlignment(.center)
            }
            Spacer()
        }
        .padding(.horizontal, 22)
        .frame(maxWidth: .infinity, maxHeight: .infinity)
    }

    private var footer: some View {
        VStack(alignment: .leading, spacing: 3) {
            HStack(spacing: 6) {
                Text("\(model.library.count) plugin")
                    .font(.system(size: 11, weight: .semibold))
                    .foregroundStyle(Theme.textSecondary)
                if !model.libraryErrors.isEmpty {
                    Text("· \(model.libraryErrors.count) gagal dimuat")
                        .font(.system(size: 11))
                        .foregroundStyle(Theme.amber)
                        .help(model.libraryErrors.map {
                            "\(URL(fileURLWithPath: $0.path).lastPathComponent): \($0.message)"
                        }.joined(separator: "\n"))
                }
                Spacer()
                if let scanned = model.scannedAt {
                    Text(Self.relativeTime(scanned))
                        .font(.system(size: 10.5))
                        .foregroundStyle(Theme.textTertiary)
                        .help("Terakhir dipindai: \(scanned.formatted(date: .abbreviated, time: .shortened))")
                }
            }
            Text("\(model.library.filter(\.isEffect).count) efek · \(model.library.filter(\.isInstrument).count) instrumen (tidak dipakai untuk masukan mikrofon)")
                .font(.system(size: 10.5))
                .foregroundStyle(Theme.textTertiary)
        }
        .padding(.horizontal, 16)
        .padding(.vertical, 10)
    }

    static func relativeTime(_ date: Date) -> String {
        let seconds = max(0, Date().timeIntervalSince(date))
        if seconds < 60 { return "baru saja" }
        if seconds < 3600 { return "\(Int(seconds / 60)) menit lalu" }
        if seconds < 86400 { return "\(Int(seconds / 3600)) jam lalu" }
        return "\(Int(seconds / 86400)) hari lalu"
    }
}

struct FilterChip: View {
    let title: String
    let count: Int
    let isOn: Bool
    let action: () -> Void

    var body: some View {
        Button(action: action) {
            HStack(spacing: 4) {
                Text(title)
                    .font(.system(size: 11, weight: .semibold))
                Text("\(count)")
                    .font(.system(size: 10, weight: .medium, design: .monospaced))
                    .opacity(0.65)
            }
            .foregroundStyle(isOn ? Color.black.opacity(0.85) : Theme.textSecondary)
            .padding(.horizontal, 9)
            .frame(height: 24)
            .background(Capsule().fill(isOn ? Theme.accent : Color.white.opacity(0.055)))
            .overlay(Capsule().strokeBorder(Color.white.opacity(isOn ? 0 : 0.07), lineWidth: 0.5))
        }
        .buttonStyle(.plain)
    }
}

struct LibraryRow: View {
    let info: PluginInfo
    let inRack: Bool
    let add: () -> Void
    @StateObject private var hover = HoverState()
    private var hovering: Bool { hover.hovering }

    var body: some View {
        HStack(spacing: 10) {
            ZStack {
                RoundedRectangle(cornerRadius: 8, style: .continuous)
                    .fill(iconTint.opacity(0.14))
                    .frame(width: 30, height: 30)
                Image(systemName: info.symbolName)
                    .font(.system(size: 12, weight: .semibold))
                    .foregroundStyle(iconTint)
            }
            VStack(alignment: .leading, spacing: 1) {
                Text(info.name)
                    .font(.system(size: 12.5, weight: .semibold))
                    .foregroundStyle(Theme.textPrimary)
                    .lineLimit(1)
                Text(subtitle)
                    .font(.system(size: 10.5))
                    .foregroundStyle(Theme.textSecondary)
                    .lineLimit(1)
            }
            Spacer(minLength: 4)
            if inRack {
                Image(systemName: "checkmark.circle.fill")
                    .font(.system(size: 11))
                    .foregroundStyle(Theme.green.opacity(0.9))
                    .help("Sudah ada di rantai efek")
            }
            Button(action: add) {
                Image(systemName: "plus")
                    .font(.system(size: 11, weight: .bold))
                    .foregroundStyle(Color.black.opacity(0.85))
                    .frame(width: 22, height: 22)
                    .background(Circle().fill(Theme.accent.opacity(hovering ? 1.0 : 0.82)))
            }
            .buttonStyle(.plain)
            .help("Tambahkan \(info.name) ke rantai efek")
        }
        .padding(.horizontal, 8)
        .padding(.vertical, 6)
        .background(RoundedRectangle(cornerRadius: 9, style: .continuous)
            .fill(hovering ? Color.white.opacity(0.055) : Color.clear))
        .contentShape(Rectangle())
        .onHover { hover.hovering = $0 }
        .onTapGesture(count: 2) { add() }
        .help(tooltip)
    }

    private var iconTint: Color {
        info.isInstrument && !info.isEffect ? Theme.teal : Theme.accent
    }

    private var subtitle: String {
        let genre = info.genreText
        if info.vendor.isEmpty { return genre }
        return genre.isEmpty ? info.vendor : "\(info.vendor) · \(genre)"
    }

    private var tooltip: String {
        var lines = ["\(info.name) — \(info.subtitle)"]
        if !info.genreText.isEmpty { lines.append(info.genreText) }
        lines.append("Klik dua kali atau tekan + untuk menambahkan ke rantai efek.")
        lines.append(info.path)
        return lines.joined(separator: "\n")
    }
}
