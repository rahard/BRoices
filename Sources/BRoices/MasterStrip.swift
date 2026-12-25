import BRoicesCore
import SwiftUI

/// Bottom strip: processed output level + gain, microphone picker, virtual output status.
struct MasterStrip: View {
    @ObservedObject var model: AppModel

    var body: some View {
        HStack(alignment: .center, spacing: 18) {
            masterGroup
            VDivider().frame(height: 62)
            micGroup
                .frame(maxWidth: .infinity, alignment: .leading)
            VDivider().frame(height: 62)
            monitorGroup
                .frame(maxWidth: .infinity, alignment: .leading)
            VDivider().frame(height: 62)
            virtualOutputGroup
        }
        .padding(.horizontal, 20)
        .padding(.vertical, 12)
        .background(Theme.panel)
    }

    // MARK: Master / output gain

    private var masterGroup: some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack(spacing: 6) {
                CaptionLabel(text: "KELUARAN · MASTER")
                Spacer()
                Text("\(Int((model.masterGain * 100).rounded()))%")
                    .numeric(10.5, weight: .semibold)
                    .foregroundStyle(Theme.textPrimary)
            }
            HStack(spacing: 11) {
                StereoMeter(reading: model.meter)
                VStack(alignment: .leading, spacing: 3) {
                    Slider(
                        value: Binding(get: { model.masterGain }, set: { model.setMasterGain($0) }),
                        in: 0...1.5
                    )
                    .controlSize(.small)
                    .tint(Theme.accent)
                    .help("Gain master (0–150%)")
                    HStack(spacing: 6) {
                        Text("Gain · 0–150%")
                            .font(.system(size: 10))
                            .foregroundStyle(Theme.textTertiary)
                        Spacer(minLength: 0)
                        Picker("", selection: Binding(
                            get: { model.stereoOutput },
                            set: { model.setStereoOutput($0) }
                        )) {
                            Text("Mono").tag(false)
                            Text("Stereo").tag(true)
                        }
                        .pickerStyle(.segmented)
                        .controlSize(.mini)
                        .labelsHidden()
                        .frame(width: 98)
                        .help("Mono: kedua kanal digabung · Stereo: kanal kiri/kanan terpisah")
                    }
                }
            }
        }
        .frame(width: 246)
    }

    // MARK: Microphone picker

    private var micGroup: some View {
        VStack(alignment: .leading, spacing: 7) {
            HStack(spacing: 8) {
                CaptionLabel(text: "MIKROFON")
                HStack(spacing: 4) {
                    Circle()
                        .fill(model.inputRunning ? Theme.green : Theme.textTertiary)
                        .frame(width: 5, height: 5)
                    Text(model.inputRunning ? "Aktif" : "Tidak aktif")
                        .font(.system(size: 10, weight: .medium))
                        .foregroundStyle(Theme.textSecondary)
                }
                Spacer(minLength: 0)
            }
            HStack(spacing: 8) {
                InputDevicePicker(model: model)
                IconActionButton(
                    symbol: "arrow.clockwise",
                    help: "Segarkan daftar perangkat masukan",
                    tint: Theme.textSecondary
                ) { model.refreshInputDevices() }
                if model.engine.inputDeviceUID.isEmpty == false {
                    SoftButton(title: "Default", symbol: "arrow.uturn.backward", tint: Theme.textSecondary) {
                        model.selectInputDevice(nil)
                    }
                    .help("Ikuti perangkat masukan default sistem")
                }
            }
            Text(micHint)
                .font(.system(size: 10.5))
                .foregroundStyle(Theme.textTertiary)
                .lineLimit(1)
        }
    }

    private var micHint: String {
        if model.inputDevices.isEmpty {
            return "Tidak ada perangkat masukan yang terdeteksi."
        }
        if model.deviceName.isEmpty {
            return "Pilih mikrofon atau antarmuka audio sebagai sumber efek."
        }
        let rate = model.sampleRate > 0 ? " · \(Int(model.sampleRate.rounded())) Hz" : ""
        return "Sumber: \(model.deviceName)\(rate) → diproses ke 48 kHz"
    }

    // MARK: Headphone monitor

    private var monitorGroup: some View {
        VStack(alignment: .leading, spacing: 7) {
            HStack(spacing: 8) {
                CaptionLabel(text: "MONITOR HEADPHONE")
                HStack(spacing: 4) {
                    Circle()
                        .fill(model.monitorRunning ? Theme.green : Theme.textTertiary)
                        .frame(width: 5, height: 5)
                    Text(model.monitorRunning ? "Aktif" : "Mati")
                        .font(.system(size: 10, weight: .medium))
                        .foregroundStyle(Theme.textSecondary)
                }
                Spacer(minLength: 0)
            }
            HStack(spacing: 8) {
                MonitorDevicePicker(model: model)
                IconActionButton(
                    symbol: model.monitorEnabled ? "headphones.circle.fill" : "headphones",
                    help: model.monitorEnabled
                        ? "Matikan monitor headphone"
                        : "Dengarkan hasil olahan lewat headphone/earphone",
                    tint: Theme.teal,
                    active: model.monitorEnabled,
                    disabled: model.monitorDevices.isEmpty
                ) { model.setMonitorEnabled(!model.monitorEnabled) }
            }
            Text(monitorHint)
                .font(.system(size: 10.5))
                .foregroundStyle(model.monitorError != nil ? Theme.danger : Theme.textTertiary)
                .lineLimit(1)
        }
    }

    private var monitorHint: String {
        if let error = model.monitorError { return error }
        if model.monitorDevices.isEmpty {
            return "Tidak ada perangkat keluaran yang terdeteksi."
        }
        if !model.monitorEnabled {
            return "Tekan ikon headphone untuk mendengarkan tanpa mengubah keluaran virtual."
        }
        let rate = model.monitorDevices.first(where: { $0.uid == model.selectedMonitorUID })?.sampleRate
            ?? model.monitorDevices.first(where: \.isDefault)?.sampleRate ?? 0
        return rate > 0 ? "Keluar ke headphone · \(Int(rate.rounded())) Hz" : "Keluar ke headphone"
    }

    // MARK: Virtual output

    private var virtualOutputGroup: some View {
        VStack(alignment: .trailing, spacing: 6) {
            HStack(spacing: 6) {
                CaptionLabel(text: "PERANGKAT VIRTUAL")
                HStack(spacing: 4) {
                    Circle()
                        .fill(driverDotColor)
                        .frame(width: 5, height: 5)
                    Text(driverStateTitle)
                        .font(.system(size: 10, weight: .medium))
                        .foregroundStyle(Theme.textSecondary)
                }
            }
            HStack(spacing: 8) {
                if !model.driverInstalled || !model.driverDevicePresent {
                    SoftButton(
                        title: model.installingDriver ? "Memasang…" : "Pasang Driver…",
                        symbol: "lock.shield",
                        prominent: true,
                        disabled: model.installingDriver
                    ) { model.installDriver() }
                    .help("Menyalin BRoices.driver ke /Library/Audio/Plug-Ins/HAL dan memulai ulang coreaudiod. Memerlukan kata sandi admin.")
                } else {
                    PillBadge(text: "BRoices", color: Theme.green)
                }
            }
            Text(driverHint)
                .font(.system(size: 10.5))
                .foregroundStyle(Theme.textTertiary)
                .lineLimit(2)
                .multilineTextAlignment(.trailing)
                .frame(maxWidth: 250, alignment: .trailing)
        }
    }

    private var driverDotColor: Color {
        if model.driverInstalled && model.driverDevicePresent { return Theme.green }
        if model.driverInstalled { return Theme.amber }
        return Theme.danger
    }

    private var driverStateTitle: String {
        if model.driverInstalled && model.driverDevicePresent { return "Siap" }
        if model.driverInstalled { return "Perlu mulai ulang" }
        return "Belum terpasang"
    }

    private var driverHint: String {
        if model.driverInstalled && model.driverDevicePresent {
            return "Pilih input \"BRoices\" di Zoom, Meet, OBS, atau aplikasi rekaman."
        }
        if model.driverInstalled {
            return "Driver ada di /Library/Audio/Plug-Ins/HAL. Jalankan: sudo killall coreaudiod"
        }
        return "Pasang driver sekali agar \"BRoices\" muncul sebagai perangkat masukan."
    }
}

// MARK: - Input device picker

struct InputDevicePicker: View {
    @ObservedObject var model: AppModel

    var body: some View {
        Menu {
            Button {
                model.selectInputDevice(nil)
            } label: {
                Label("Default sistem", systemImage: "gearshape")
            }
            Divider()
            ForEach(model.inputDevices) { device in
                Button {
                    model.selectInputDevice(device)
                } label: {
                    let current = !model.selectedInputUID.isEmpty && model.selectedInputUID == device.uid
                    Label("\(device.name) — \(device.detail)", systemImage: current ? "checkmark.circle.fill" : "mic")
                }
            }
        } label: {
            HStack(spacing: 7) {
                Image(systemName: "mic.fill")
                    .font(.system(size: 11, weight: .semibold))
                    .foregroundStyle(Theme.accent)
                Text(selectedTitle)
                    .font(.system(size: 12, weight: .medium))
                    .foregroundStyle(Theme.textPrimary)
                    .lineLimit(1)
                    .truncationMode(.middle)
                Spacer(minLength: 0)
                Image(systemName: "chevron.up.chevron.down")
                    .font(.system(size: 9, weight: .semibold))
                    .foregroundStyle(Theme.textTertiary)
            }
            .padding(.horizontal, 10)
            .frame(height: 30)
            .frame(minWidth: 220, idealWidth: 260, maxWidth: 340)
            .background(RoundedRectangle(cornerRadius: 8, style: .continuous).fill(Theme.card))
            .overlay(RoundedRectangle(cornerRadius: 8, style: .continuous).strokeBorder(Theme.cardBorder, lineWidth: 0.8))
        }
        .menuStyle(.borderlessButton)
        .menuIndicator(.hidden)
        .fixedSize(horizontal: false, vertical: true)
        .help("Pilih mikrofon atau antarmuka audio yang diproses")
    }

    private var selectedTitle: String {
        if let match = model.inputDevices.first(where: { $0.uid == model.selectedInputUID }) {
            return match.name
        }
        if let fallback = model.inputDevices.first(where: \.isDefault) {
            return fallback.name
        }
        return model.inputDevices.isEmpty ? "Tidak ada perangkat" : "Default sistem"
    }
}

// MARK: - Monitor output device picker

struct MonitorDevicePicker: View {
    @ObservedObject var model: AppModel

    var body: some View {
        Menu {
            Button {
                model.selectMonitorDevice(nil)
            } label: {
                Label("Default sistem", systemImage: "gearshape")
            }
            Divider()
            ForEach(model.monitorDevices) { device in
                Button {
                    model.selectMonitorDevice(device)
                } label: {
                    let current = !model.selectedMonitorUID.isEmpty && model.selectedMonitorUID == device.uid
                    Label("\(device.name) — \(device.detail)",
                          systemImage: current ? "checkmark.circle.fill" : "headphones")
                }
            }
        } label: {
            HStack(spacing: 7) {
                Image(systemName: "headphones")
                    .font(.system(size: 11, weight: .semibold))
                    .foregroundStyle(Theme.teal)
                Text(selectedTitle)
                    .font(.system(size: 12, weight: .medium))
                    .foregroundStyle(Theme.textPrimary)
                    .lineLimit(1)
                    .truncationMode(.middle)
                Spacer(minLength: 0)
                Image(systemName: "chevron.up.chevron.down")
                    .font(.system(size: 9, weight: .semibold))
                    .foregroundStyle(Theme.textTertiary)
            }
            .padding(.horizontal, 10)
            .frame(height: 30)
            .frame(minWidth: 150, idealWidth: 180, maxWidth: 240)
            .background(RoundedRectangle(cornerRadius: 8, style: .continuous).fill(Theme.card))
            .overlay(RoundedRectangle(cornerRadius: 8, style: .continuous).strokeBorder(Theme.cardBorder, lineWidth: 0.8))
        }
        .menuStyle(.borderlessButton)
        .menuIndicator(.hidden)
        .fixedSize(horizontal: false, vertical: true)
        .help("Pilih perangkat keluaran untuk mendengarkan hasil olahan (headphone/earphone)")
    }

    private var selectedTitle: String {
        if let match = model.monitorDevices.first(where: { $0.uid == model.selectedMonitorUID }) {
            return match.name
        }
        if let fallback = model.monitorDevices.first(where: \.isDefault) {
            return fallback.name
        }
        return model.monitorDevices.isEmpty ? "Tidak ada perangkat" : "Default sistem"
    }
}

// MARK: - Meter

struct StereoMeter: View {
    let reading: AudioEngineController.MeterReading

    var body: some View {
        HStack(alignment: .bottom, spacing: 3) {
            MeterBar(peak: reading.peakLeft)
            MeterBar(peak: reading.peakRight)
        }
        .frame(width: 19, height: 34)
        .help(String(format: "Peak L %.1f dBFS · R %.1f dBFS", dB(reading.peakLeft), dB(reading.peakRight)))
    }

    private func dB(_ value: Float) -> Double {
        value <= 0.00001 ? -120 : 20 * log10(Double(value))
    }
}

struct MeterBar: View {
    let peak: Float

    var body: some View {
        GeometryReader { geo in
            let height = geo.size.height
            let normalized = pow(Double(min(max(peak, 0), 1)), 0.5)
            let fill = min(height, height * CGFloat(normalized))
            ZStack(alignment: .bottom) {
                RoundedRectangle(cornerRadius: 2.5, style: .continuous)
                    .fill(Color.white.opacity(0.07))
                RoundedRectangle(cornerRadius: 2.5, style: .continuous)
                    .fill(
                        LinearGradient(
                            colors: [Theme.meterLow, Theme.meterLow, Theme.meterMid, Theme.meterHigh],
                            startPoint: .bottom,
                            endPoint: .top
                        )
                    )
                    .frame(height: max(fill > 0 ? 2 : 0, fill))
            }
        }
        .frame(width: 8)
        .animation(.linear(duration: 0.06), value: peak)
    }
}
