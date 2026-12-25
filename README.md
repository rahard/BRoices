# BRoices — Virtual Audio Input with VST3 Effects

**Versi 1.3 · 2026 · Budi Rahardjo (@rahard)**

Native macOS app yang membaca microphone, meneruskan audio melalui rantai efek VST3, dan mengekspos hasilnya sebagai perangkat audio input virtual agar bisa dipilih di Zoom, Google Meet, OBS, dsb.

## Arsitektur

```
Mikrofon ──▶ AUHAL capture ──▶ VST3 chain ──▶ ring buffer shared memory
                                              │        │
                                              │        └──▶ AudioUnit output ──▶ headphone (monitor)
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

### Monitor headphone

Hasil olahan (setelah rantai VST3 + gain master + mode mono/stereo) dapat didengarkan langsung lewat headphone/earphone:

- Di bagian **Monitor Headphone** pada strip bawah, pilih perangkat keluaran (headphone/earphone) lalu tekan ikon headphone untuk mengaktifkan/mematikan monitor.
- Engine menambahkan AudioUnit HAL output terpisah yang membaca ring buffer monitor 32768-frame (48 kHz stereo float, lock-free single-producer/single-consumer) dan mengeluarkan sinyal ke perangkat pilihan, dengan resampling bila laju perangkat bukan 48 kHz.
- Perangkat virtual BRoices dikecualikan dari daftar keluaran (dan ditolak engine) untuk mencegah feedback ke input virtual.
- Audio tetap mengalir ke perangkat virtual saat monitor aktif; pilihan monitor (`monitorEnabled`, `monitorDeviceUID`) disimpan di file sesi (versi 4).

### Shared memory (ABI)

Header (`Sources/CVST3/include/BRoicesShared.h`):

| Field | Isi |
|---|---|
| `magic`, `version`, `channels`, `sampleRate`, `ringBits`, `frameBytes` | validasi format (`0x4252314B`, versi 1, 2 ch, 48 kHz, 32768 frame, 8 byte/frame) |
| `producerPid` | PID proses yang memiliki segmen (0 = belum ada). Lihat catatan single-producer di bawah. |
| `writeSeq` | jumlah frame yang sudah diproduksi; slot ring untuk frame N = `N & 0x7FFF`. Diakses dengan `__atomic` release/acquire. |
| `active` | 1 selama app menangkap & memproduksi audio; 0 saat berhenti. Driver mengeluarkan silence bila 0. |
| `cpuLoad`, `peakL/R`, `rmsL/R` | diagnostik untuk UI. |

- Segmen dibuat di `$TMPDIR/com.brahard.BRoices.shm` (POSIX `shm_open`), ukuran 266240 byte (dibulatkan OS ke 278528).
- Driver membuka segmen read-only, memetakan 4096 byte header + ring. Bila `active == 0` atau belum ada data yang cukup, `DoIOOperation` mengeluarkan silence.
- Driver mengejar `writeSeq - 1440` frame (~30 ms) sebagai target latensi awal.
- **Single-producer**: hanya satu proses yang boleh menulis ring dan mengubah `active`. Proses lain (mis. `broices-cli devices` yang menjalankan engine sendiri) membuka segmen sebagai *passive opener*: tidak menulis ring, tidak memanggil `stop()`-nya sendiri untuk mematikan `active`. Bila proses pemilik mati, `producerPid` miliknya dibersihkan dan proses baru boleh mengambil alih.

## Install

### 1. Bangun

Pastikan Xcode/CLT tersedia, lalu:

```bash
./scripts/build-app.sh
```

Ini menghasilkan `build/BRoices.app` dan driver `BRoices.driver` di dalamnya.

Opsi: `--debug` untuk build debug, `--install` untuk sekaligus menyalin app ke `/Applications`.

### 2. Pasang Driver

Perlu akses root:

```bash
sudo ./scripts/install-driver.sh
```

Script ini menyalin `BRoices.driver` ke `/Library/Audio/Plug-Ins/HAL/`, mengatur kepemilikan `root:wheel`, me-restart `coreaudiod`, dan memeriksa apakah perangkat sudah terdaftar. Setelah selesai, "BRoices" akan muncul dalam daftar perangkat audio input di System Settings → Sound dan di aplikasi lain.

### 3. Berikan Akses Mikrofon

Pada peluncuran pertama, macOS akan menampilkan prompt permintaan akses mikrofon. Klik **Allow**. Jika terlewat, buka **System Settings → Privacy & Security → Microphone** dan aktifkan BRoices.

### 4. Jalankan

```bash
open build/BRoices.app
```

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
# Output (driver terpasang, app berjalan):
# Status    : penangkapan aktif
# Mikrofon  : USB PnP Audio Device
# Sample    : 48000 Hz
# CPU       : 0.0%
# Perangkat masukan (CoreAudio):
#   * USB PnP Audio Device  [1 ch · 48000 Hz · default]
#       UID: AppleUSBAudioEngine:...
#     BRoices  [2 ch · 48000 Hz]
#       UID: com.brahard.BRoices.Device
#     ...
# Perangkat virtual "BRoices" terdeteksi sebagai input audio.
```

Jika driver belum terpasang, baris terakhir berbunyi:

```
# Driver virtual BRoices belum terpasang di /Library/Audio/Plug-Ins/HAL/BRoices.driver.
# Jalankan: sudo scripts/install-driver.sh
```

> Catatan: `devices` menjalankan engine sebentar untuk probe. Bila app BRoices sudah berjalan, CLI membuka segmen yang sama sebagai passive opener dan tidak mengganggu audio yang sedang mengalir.

## Verifikasi

Cara tercepat — jalankan skrip verifikasi (driver terpasang + app berjalan):

```bash
./scripts/verify-audio.sh
```

Skrip ini mengompilasi dua probe kecil dari `scripts/verify/` ke `build/verify/` lalu menjalankannya:

- `shmread` — membaca header shared memory: `magic`, `active`, `writeSeq`, meter. `writeSeq` harus naik ~49152 per detik (48 kHz × 1 frame) dan `active=1`.
- `devio` — client CoreAudio HAL standar (mekanisme yang sama dengan Zoom/Meet/OBS) yang membuka device UID `com.brahard.BRoices.Device`, menjalankan IOProc 1,5 detik, dan melaporkan `calls`, `frames`, `peak`. `peak > 0` berarti audio dari mikrofon benar-benar sampai ke client lewat driver.

Output yang diharapkan:

```
==> Shared memory (app producer -> ring)
magic=4252314b version=1 ch=2 rate=48000 ringBits=15 frameBytes=8
writeSeq=... active=1 cpu=0.003 peakL=0.00059 ...
writeSeq after 0.5s=... (delta ~24064 frames, ~48128 fps)

==> CoreAudio client (ring -> HAL driver -> client)
translate uid -> st=0 dev=99
stream format -> st=0 rate=48000 ch=2 flags=9 bpf=8
create ioproc -> 0
start -> 0
calls=141 frames=72192 peak=0.001229
```

### 1. Driver terdaftar

```bash
system_profiler SPAudioDataType | grep -A6 "BRoices:"
```
Harus menunjukkan `Input Channels: 2`, `Manufacturer: BRhar`, `Current SampleRate: 48000`, `Transport: Virtual`.

### 2. coreaudiod memuat driver

```bash
pgrep -lf "Core Audio Driver (BRoices.driver)"
```

### 3. Rekam dari BRoices dengan ffmpeg

```bash
ffmpeg -f avfoundation -list_devices true -i ""
# cari index "BRoices" di daftar audio devices

ffmpeg -f avfoundation -i ":<index>" -t 3 -ar 48000 -ac 2 /tmp/broices.wav
ffmpeg -i /tmp/broices.wav -af volumedetect -f null -
```
`max_volume` harus lebih tinggi daripada rekaman langsung dari mikrofon (atau non-silent bila ada suara). Di mesin uji: BRoices `-48 dB` vs mic langsung `-65 dB` pada kondisi ruangan sunyi.

### 4. Uji di aplikasi nyata

Pilih **BRoices** sebagai input di Zoom / Google Meet / OBS / QuickTime, lalu bicara. Meter di app BRoices dan meter di aplikasi tersebut harus bergerak bersamaan. Jika mengaktifkan plugin di rack, suara yang keluar harus sudah terproses.

## Troubleshooting

### Driver belum muncul setelah install

```bash
sudo launchctl kickstart -k system/com.apple.audio.coreaudiod
```
Lalu cek `system_profiler SPAudioDataType`. Jika masih belum muncul, coba logout/login atau restart.

### App tidak membuat perangkat input virtual

Pastikan driver terinstal (`/Library/Audio/Plug-Ins/HAL/BRoices.driver` ada dan berisi `Contents/MacOS/BRoicesDriver`). Jika masih tidak muncul, coba logout/login atau restart. Cek juga bahwa `coreaudiod` dijalankan ulang setelah driver diganti.

### Perangkat muncul tetapi suara di aplikasi lain hening

1. Pastikan app BRoices berjalan dan statusnya "penangkapan aktif" (`broices-cli devices`).
2. Cek `build/verify/shmread` (atau jalankan `./scripts/verify-audio.sh`): `active` harus `1` dan `writeSeq` naik.
3. Jalankan `build/verify/devio`; bila `peak=0`:
   - Pastikan mikrofon yang dipilih di app tidak sedang mute / tidak menghasilkan sinyal.
   - Restart app (atau `killall BRoices` lalu buka lagi) — engine menandai `active=1` ulang saat start.
4. Segmen shm berada di `$TMPDIR` user yang menjalankan app (`/var/folders/.../T/com.brahard.BRoices.shm`). Jangan menghapusnya saat app berjalan; app membuat ulang saat start berikutnya.

### Driver crash / tidak termuat setelah update

Driver ditandatangani ad-hoc. Setelah build ulang, pasang ulang lewat `sudo ./scripts/install-driver.sh` (perlu root; script menyalin versi baru dan me-restart `coreaudiod`).

### TCC mic permission ditolak

Buka **System Settings → Privacy & Security → Microphone**, cari BRoices, dan aktifkan.

### Masalah dengan CLI / probe plugin

- `broices-cli devices` dan `probe` menjalankan engine sendiri; jangan jalankan bersamaan dengan app yang sedang aktif memproses audio jika tidak perlu — CLI akan bersikap passive dan tidak menghentikan audio app.
- Untuk probe plugin, gunakan `broices-cli probe <nama-plugin> --seconds 2 --json` lalu periksa `peak`/`rms`.

## API (untuk pengembangan)

Package `BRoicesCore` mengekspos:

- `AudioEngineController` — start/stop engine, atur perangkat input, kelola rantai VST, dan monitor headphone (`setMonitorEnabled`, `setMonitorDevice`).
- `VSTPluginInstance` — muat plugin, baca/tulis parameter, proses audio.
- `PluginScanner` — pindai folder VST3, caching.
- `AudioDeviceCatalog` — enumerasi perangkat input dan output, device ID/UID.
- `DriverStatus` — cek apakah driver terinstal dan perangkat "BRoices" ada.

Lihat kode di `Sources/BRoicesCore/` untuk detail.
