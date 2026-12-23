# BRoices — Virtual Audio Input with VST3 Effects

Native macOS app yang membaca microphone, meneruskan audio melalui rantai efek VST3, dan mengekspos hasilnya sebagai perangkat audio input virtual agar bisa dipilih di Zoom, Google Meet, OBS, dsb.

## Arsitektur

```
Mikrofon ──▶ AUHAL capture ──▶ VST3 chain ──▶ ring buffer shared memory
                                                     │
                                                     ▼
                                       BRoicesDriver (HAL plug-in, coreaudiod)
                                                     │
                                                     ▼
                                        "BRoices" audio input device
                                        (Zoom / Meet / OBS / recorder)
```

- **BRoices.app** — proses utama: capture AUHAL, proses VST3, tulis ke ring buffer shared memory (producer).
- **BRoicesDriver.driver** — ekstensi HAL (AudioServerPlugIn) yang diinstal ke `/Library/Audio/Plug-Ins/HAL/`. coreaudiod memuatnya; driver menjadi perangkat audio input baru bernama "BRoices" yang bisa dipilih di aplikasi lain.
- Shared memory ABI: 4096-byte header + 32768-frame ring buffer stereo float32 pada 48 kHz. Header ditandai magic `0x4252314B`. App dan driver berkomunikasi tanpa copy besar via POSIX shared memory.

## Install

### 1. Bangun

Pastikan Xcode/CLT tersedia, lalu:

```bash
./scripts/build-app.sh
```

Ini menghasilkan `build/BRoices.app` dan driver `BRoices.driver` di dalamnya.

### 2. Pasang Driver

Perlu akses root:

```bash
sudo ./scripts/install-driver.sh
```

Script ini menyalin `BRoices.driver` ke `/Library/Audio/Plug-Ins/HAL/` dan me-restart `coreaudiod`. Setelah selesai, "BRoices" akan muncul dalam daftar perangkat audio input di System Settings → Sound dan di aplikasi lain.

### 3. Berikan Akses Mikrofon

Pada peluncuran pertama, macOS akan menampilkan prompt permintaan akses mikrofon. Klik **Allow**. Jika terlewat, buka **System Settings → Privacy & Security → Microphone** dan aktifkan BRoices.

## Paket VST3

BRoices memindai lokasi standar:

- `~/Library/Audio/Plug-Ins/VST3/`
- `/Library/Audio/Plug-Ins/VST3/`

Untuk melihat daftar plugin yang terdeteksi:

```bash
./build/BRoices.app/Contents/MacOS/broices-scan
```

## CLI

Utilitas command-line `broices-cli` tersedia di:

```bash
./build/BRoices.app/Contents/MacOS/broices-cli <command>
```

Perintah:

| Command | Fungsi |
|---|---|
| `scan [--json]` | Pindai dan tampilkan semua plugin VST3. |
| `probe <nama> [--seconds N] [--json]` | Render plugin offline, laporkan peak/rms. |
| `devices` | Tampilkan perangkat input CoreAudio dan status driver. |

Contoh:

```bash
./build/BRoices.app/Contents/MacOS/broices-cli devices
# Output:
# Status    : penangkapan aktif
# Mikrofon  : USB PnP Audio Device
# Sample    : 48000 Hz
# Driver virtual BRoices belum terpasang di /Library/Audio/Plug-Ins/HAL/BRoices.driver.
# Jalankan: sudo scripts/install-driver.sh
```

## Troubleshooting

### Driver belum muncul setelah install

```bash
# Pastikan coreaudiod sudah memuat ulang
sudo launchctl kickstart -k system/com.apple.audio.coreaudiod
```

### App tidak membuat perangkat input virtual

Pastikan driver terinstal (`/Library/Audio/Plug-Ins/HAL/BRoices.driver` ada). Jika masih tidak muncul, coba logout/login atau restart.

### TCC mic permission ditolak

Buka **System Settings → Privacy & Security → Microphone**, cari BRoices, dan aktifkan.

## API (untuk pengembangan)

Package `BRoicesCore` mengekspos:

- `AudioEngineController` — start/stop engine, atur perangkat input, kelola rantai VST.
- `VSTPluginInstance` — muat plugin, baca/tulis parameter, proses audio.
- `PluginScanner` — pindai folder VST3, caching.
- `AudioDeviceCatalog` — enumerasi perangkat input, device ID/UID.
- `DriverStatus` — cek apakah driver terinstal dan perangkat "BRoices" ada.

Lihat kode di `Sources/BRoicesCore/` untuk detail.
