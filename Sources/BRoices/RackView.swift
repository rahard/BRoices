import BRoicesCore
import SwiftUI

// MARK: - Rack list

struct RackView: View {
    @ObservedObject var model: AppModel

    var body: some View {
        if model.slots.isEmpty {
            EmptyRackView(model: model)
        } else {
            ScrollView {
                LazyVStack(spacing: 10) {
                    ForEach(Array(model.slots.enumerated()), id: \.element.id) { index, slot in
                        RackSlotCard(model: model, slot: slot, index: index, count: model.slots.count)
                            .id(slot.id)
                    }
                    Text("Mikrofon → plugin 1 → plugin 2 → master → perangkat virtual \"BRoices\". Plugin efek memproses audio secara berurutan dari atas ke bawah.")
                        .font(.system(size: 10.5))
                        .foregroundStyle(Theme.textTertiary)
                        .multilineTextAlignment(.center)
                        .padding(.top, 2)
                        .padding(.bottom, 16)
                }
                .padding(.horizontal, 20)
                .padding(.top, 14)
            }
        }
    }
}

// MARK: - Empty state

struct EmptyRackView: View {
    @ObservedObject var model: AppModel

    var body: some View {
        VStack(spacing: 14) {
            Spacer(minLength: 12)
            ZStack {
                Circle().fill(Theme.accent.opacity(0.1)).frame(width: 92, height: 92)
                Circle().strokeBorder(Theme.accent.opacity(0.28), lineWidth: 1).frame(width: 92, height: 92)
                Image(systemName: "slider.vertical.3")
                    .font(.system(size: 34, weight: .light))
                    .foregroundStyle(Theme.accent)
            }
            VStack(spacing: 5) {
                Text("Rantai efek masih kosong")
                    .font(.system(size: 18, weight: .bold))
                    .foregroundStyle(Theme.textPrimary)
                Text("Tambahkan efek VST3 dari Library di kiri. Suara mikrofon melewati plugin secara berurutan, lalu dikeluarkan sebagai perangkat input virtual \"BRoices\".")
                    .font(.system(size: 12.5))
                    .foregroundStyle(Theme.textSecondary)
                    .multilineTextAlignment(.center)
                    .frame(maxWidth: 470)
                    .fixedSize(horizontal: false, vertical: true)
            }
            suggestions
            HStack(spacing: 16) {
                hint(symbol: "mic", text: "Pilih mikrofon di bagian Master di bawah")
                hint(symbol: "speaker.wave.2", text: "Pilih input \"BRoices\" di Zoom, Meet, OBS, atau aplikasi rekaman")
            }
            .padding(.top, 4)
            Spacer(minLength: 12)
        }
        .padding(.horizontal, 30)
        .frame(maxWidth: .infinity, maxHeight: .infinity)
    }

    @ViewBuilder
    private var suggestions: some View {
        if model.library.isEmpty && model.isScanning {
            HStack(spacing: 8) {
                ProgressView().controlSize(.small)
                Text("Memindai plugin VST3…")
                    .font(.system(size: 12, weight: .medium))
                    .foregroundStyle(Theme.textSecondary)
            }
        } else if model.library.isEmpty {
            SoftButton(title: "Pindai Plugin VST3", symbol: "arrow.triangle.2.circlepath", prominent: true) {
                model.rescan()
            }
        } else if model.categoryFilter == .effects && model.filteredPlugins.isEmpty {
            Text("Belum ada efek VST3 terpasang.")
                .font(.system(size: 12))
                .foregroundStyle(Theme.textSecondary)
        } else {
            HStack(spacing: 8) {
                Text("Mulai cepat:")
                    .font(.system(size: 11, weight: .semibold))
                    .foregroundStyle(Theme.textTertiary)
                ForEach(suggestionsList) { info in
                    SoftButton(title: info.name, symbol: "plus", tint: Theme.accent) {
                        model.addPlugin(info)
                    }
                }
            }
        }
    }

    private var suggestionsList: [PluginInfo] {
        var picks: [PluginInfo] = []
        let preferred = ["ValhallaSupermassive", "TAL-Chorus-LX", "MJUCjr", "Dexed", "Surge XT", "FB-7999"]
        for name in preferred {
            if let info = model.library.first(where: {
                $0.isEffect && $0.name.localizedCaseInsensitiveContains(name)
            }), !picks.contains(info) {
                picks.append(info)
                if picks.count == 3 { break }
            }
        }
        if picks.count < 3 {
            for info in model.library where info.isEffect && !picks.contains(info) {
                picks.append(info)
                if picks.count == 3 { break }
            }
        }
        if picks.isEmpty {
            for info in model.library where !picks.contains(info) {
                picks.append(info)
                if picks.count == 3 { break }
            }
        }
        return picks
    }

    private func hint(symbol: String, text: String) -> some View {
        HStack(spacing: 5) {
            Image(systemName: symbol).font(.system(size: 10.5)).foregroundStyle(Theme.textTertiary)
            Text(text).font(.system(size: 11)).foregroundStyle(Theme.textTertiary)
        }
    }
}

// MARK: - Slot card

struct RackSlotCard: View {
    @ObservedObject var model: AppModel
    @ObservedObject var slot: RackSlot
    let index: Int
    let count: Int
    @StateObject private var hover = HoverState()
    private var hovering: Bool { hover.hovering }

    var body: some View {
        VStack(alignment: .leading, spacing: 0) {
            header
                .padding(.horizontal, 14)
                .padding(.vertical, 13)
            if !slot.visibleParameters.isEmpty {
                Rectangle().fill(Theme.hairline).frame(height: 1)
                parametersToggle
                if slot.expanded {
                    Rectangle().fill(Theme.hairline).frame(height: 1).padding(.horizontal, 14)
                    ScrollView {
                        ParameterListView(model: model, slot: slot, rowSpacing: 6)
                            .padding(.horizontal, 14)
                            .padding(.vertical, 9)
                    }
                    // 7 rows fit exactly (7 × 26 pt + 6 × 6 pt spacing + 18 pt vertical padding = 236 pt).
                    .frame(height: min(CGFloat(slot.visibleParameters.count) * 32 + 12, 236))
                }
            }
        }
        .background(
            RoundedRectangle(cornerRadius: 14, style: .continuous)
                .fill(slot.bypassed ? Theme.card.opacity(0.72) : Theme.card)
        )
        .overlay(
            RoundedRectangle(cornerRadius: 14, style: .continuous)
                .strokeBorder(borderColor, lineWidth: selected ? 1.4 : 0.8)
        )
        .shadow(color: .black.opacity(0.28), radius: 10, y: 4)
        .onHover { hover.hovering = $0 }
        .onTapGesture { model.selectedSlotID = slot.id }
    }

    private var selected: Bool { model.selectedSlotID == slot.id }

    private var borderColor: Color {
        if selected { return Theme.accent.opacity(slot.bypassed ? 0.35 : 0.7) }
        return hovering ? Theme.cardBorder.opacity(1.0) : Theme.cardBorder.opacity(0.6)
    }

    private var header: some View {
        HStack(spacing: 11) {
            // Position badge
            Text("\(index + 1)")
                .font(.system(size: 12, weight: .bold, design: .rounded))
                .foregroundStyle(slot.bypassed ? Theme.textTertiary : Theme.accent)
                .frame(width: 26, height: 26)
                .background(Circle().fill(slot.bypassed ? Color.white.opacity(0.05) : Theme.accentSoft))
                .overlay(Circle().strokeBorder(slot.bypassed ? Color.white.opacity(0.08) : Theme.accent.opacity(0.35), lineWidth: 0.8))

            // Type icon
            ZStack {
                RoundedRectangle(cornerRadius: 9, style: .continuous)
                    .fill((slot.isInstrumentLike ? Theme.teal : Theme.accent).opacity(0.14))
                    .frame(width: 34, height: 34)
                Image(systemName: slot.info.symbolName)
                    .font(.system(size: 14, weight: .semibold))
                    .foregroundStyle(slot.isInstrumentLike ? Theme.teal : Theme.accent)
            }

            VStack(alignment: .leading, spacing: 3) {
                HStack(spacing: 6) {
                    Text(slot.info.name)
                        .font(.system(size: 14, weight: .semibold))
                        .foregroundStyle(slot.bypassed ? Theme.textTertiary : Theme.textPrimary)
                        .lineLimit(1)
                    if slot.bypassed {
                        PillBadge(text: "Bypass", color: Theme.amber)
                    }
                    if model.editorSlotIDs.contains(slot.id) {
                        PillBadge(text: "Editor terbuka", color: Theme.teal)
                    }
                    if !slot.isEffectLike {
                        PillBadge(text: "Instrumen", color: Theme.teal)
                    }
                }
                Text(metaLine)
                    .font(.system(size: 11))
                    .foregroundStyle(Theme.textSecondary)
                    .lineLimit(1)
            }

            Spacer(minLength: 6)

            HStack(spacing: 6) {
                IconActionButton(
                    symbol: "power",
                    help: slot.bypassed ? "Aktifkan plugin (keluar dari bypass)" : "Bypass plugin (lewati pemrosesan)",
                    tint: Theme.teal,
                    active: !slot.bypassed
                ) { model.toggleBypass(slot) }

                SoftButton(
                    title: "Editor",
                    symbol: "macwindow",
                    tint: Theme.textPrimary,
                    prominent: true
                ) { model.openEditor(slot) }

                IconActionButton(symbol: "chevron.up", help: "Pindah ke atas", tint: Theme.textSecondary,
                                 disabled: index == 0) { model.moveSlot(slot, by: -1) }
                IconActionButton(symbol: "chevron.down", help: "Pindah ke bawah", tint: Theme.textSecondary,
                                 disabled: index == count - 1) { model.moveSlot(slot, by: 1) }
                IconActionButton(symbol: "trash", help: "Hapus dari rantai", tint: Theme.danger) { model.removeSlot(slot) }
            }
        }
    }

    private var metaLine: String {
        var parts: [String] = []
        if !slot.info.vendor.isEmpty { parts.append(slot.info.vendor) }
        if !slot.info.version.isEmpty { parts.append("v\(slot.info.version)") }
        let io = "\(slot.plugin.inputChannels)→\(slot.plugin.outputChannels) ch"
        parts.append(io)
        let genre = slot.info.genreText
        if !genre.isEmpty { parts.append(genre) }
        return parts.joined(separator: " · ")
    }

    private var parametersToggle: some View {
        Button {
            withAnimation(.easeInOut(duration: 0.16)) { slot.expanded.toggle() }
        } label: {
            HStack(spacing: 6) {
                Image(systemName: "chevron.right")
                    .font(.system(size: 9, weight: .bold))
                    .foregroundStyle(Theme.textTertiary)
                    .rotationEffect(.degrees(slot.expanded ? 90 : 0))
                Text("Parameter")
                    .font(.system(size: 11.5, weight: .semibold))
                    .foregroundStyle(Theme.textSecondary)
                Text("\(slot.visibleParameters.count)")
                    .numeric(10)
                    .foregroundStyle(Theme.textTertiary)
                    .padding(.horizontal, 6)
                    .padding(.vertical, 1.5)
                    .background(Capsule().fill(Color.white.opacity(0.06)))
                Spacer()
                Text(slot.expanded ? "Sembunyikan" : "Tampilkan kontrol generik")
                    .font(.system(size: 10.5))
                    .foregroundStyle(Theme.textTertiary)
            }
            .padding(.horizontal, 16)
            .frame(height: 32)
            .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .help(slot.expanded ? "Sembunyikan parameter" : "Tampilkan parameter sebagai slider generik")
    }
}

// MARK: - Parameter list

struct ParameterListView: View {
    @ObservedObject var model: AppModel
    @ObservedObject var slot: RackSlot
    var rowSpacing: CGFloat = 6

    var body: some View {
        if slot.visibleParameters.isEmpty {
            Text("Plugin ini tidak memiliki parameter yang dapat diatur dari host. Gunakan editor native bila tersedia.")
                .font(.system(size: 11))
                .foregroundStyle(Theme.textSecondary)
                .frame(maxWidth: .infinity, alignment: .leading)
        } else {
            LazyVStack(spacing: rowSpacing) {
                ForEach(slot.visibleParameters) { param in
                    ParameterRow(model: model, slot: slot, param: param)
                }
            }
        }
    }
}

struct ParameterRow: View {
    @ObservedObject var model: AppModel
    @ObservedObject var slot: RackSlot
    let param: PluginParameter

    private var value: Double {
        slot.values[param.id] ?? param.defaultValue
    }

    var body: some View {
        HStack(spacing: 10) {
            Text(param.title)
                .font(.system(size: 11, weight: .medium))
                .foregroundStyle(Theme.textSecondary)
                .lineLimit(1)
                .truncationMode(.tail)
                .frame(width: 168, alignment: .leading)
                .help(param.title)
            Slider(
                value: Binding(
                    get: { value },
                    set: { model.setParameter(slot: slot, parameter: param, value: $0) }
                ),
                in: 0...1
            )
            .controlSize(.small)
            .tint(Theme.accent)
            Text(slot.displays[param.id] ?? String(format: "%.0f%%", value * 100))
                .numeric(10.5)
                .foregroundStyle(Theme.textPrimary)
                .lineLimit(1)
                .minimumScaleFactor(0.72)
                .frame(width: 96, alignment: .trailing)
                .help(String(format: "Nilai ternormalisasi: %.3f", value))
        }
        .frame(height: 26)
    }
}
