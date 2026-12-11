# WattWise UMKM

Sistem monitoring konsumsi listrik dan rekomendasi penghematan energi berbasis IoT.
Studi kasus: warung makan. Proyek UAS Internet of Things, sub-tema ST-03 (Manajemen
Energi dan Lingkungan Perkotaan untuk Fasilitas Kota dan UMKM), D3 Teknik Informatika,
Sekolah Vokasi, Universitas Sebelas Maret, 2026.

## Ringkasan

Pemilik warung umumnya hanya melihat total tagihan listrik, sehingga tidak tahu alat
mana yang paling boros dan kapan pemborosan terjadi. WattWise memantau daya dan energi
tiga alat utama (freezer, rice cooker, AC), keberadaan orang (PIR), suhu dan kelembapan
(DHT22), serta kadar gas (MQ2). ESP32 menghitung energi (kWh), biaya, proyeksi bulanan,
dan penghematan terhadap baseline, lalu mengevaluasi tujuh aturan rekomendasi (R1-R7).
Jika alat pemanas menyala tanpa orang melebihi batas waktu, relay memutusnya secara
otomatis. Data dikirim lewat MQTT ke ThingsBoard, dan satu dashboard memantau beberapa
dapur sekaligus.

## Fitur

- Pengukuran daya tiga alat, akumulasi energi (kWh), dan estimasi biaya (Rp)
- Proyeksi biaya bulanan dan penghematan terhadap baseline
- Aturan rekomendasi R1-R7 yang transparan (if-else, dapat diubah)
- Peringatan lokal: layar OLED, buzzer, dan LED (tetap jalan saat internet putus)
- Pemutusan otomatis pemanas lewat relay, dengan tombol reset manual
- Pengiriman telemetri ke ThingsBoard lewat MQTT dengan sambung ulang otomatis
- Dashboard satu halaman ringkasan semua dapur dan halaman detail per dapur

## Arsitektur

```
Tiap dapur (1 ESP32 per dapur)
  Potensiometer x3 (pengganti sensor arus), PIR, DHT22, MQ2
        |
      ESP32 --> OLED, buzzer, LED, relay --> pemanas
        |
   WiFi + MQTT (token berbeda tiap device)
        |
   ThingsBoard Cloud  (Dapur 1, Dapur 2, ... Dapur n)
        |
   Dashboard: Ringkasan semua dapur --> Detail dapur terpilih
```

## Struktur repositori

| Folder / file | Isi |
|---|---|
| `firmware/sketch.ino` | Kode ESP32 (Arduino C++) |
| `firmware/diagram.json` | Rangkaian proyek Wokwi |
| `firmware/libraries.txt` | Daftar library untuk Wokwi |
| `firmware/secrets.example.h` | Contoh berkas kredensial (isi placeholder) |
| `thingsboard/dashboard-wattwise.json` | Export dashboard ThingsBoard |
| `docs/` | Laporan teknis (PDF) dan gambar |
| `data/` | Data uji hasil ekspor ThingsBoard |

## Peta pin ESP32

| Komponen | Pin |
|---|---|
| Potensiometer freezer, rice cooker, AC | GPIO34, GPIO35, GPIO32 |
| MQ2 (AOUT) | GPIO33 |
| PIR (OUT) | GPIO27 |
| DHT22 (data) | GPIO4 |
| OLED SSD1306 (SDA, SCL) | GPIO21, GPIO22 |
| Buzzer | GPIO25 |
| LED alert (lewat resistor 220 ohm) | GPIO2 |
| Modul relay (IN) | GPIO26 |
| Tombol reset (ke GND, INPUT_PULLUP) | GPIO13 |

Potensiometer mewakili keluaran sensor arus (0-6 A) karena Wokwi tidak menyediakan
sensor arus atau daya. Pada perangkat keras asli, potensiometer diganti sensor daya
PZEM-004T.

## Cara menjalankan (simulasi Wokwi)

1. Buat proyek baru di [wokwi.com](https://wokwi.com) (ESP32).
2. Salin isi `firmware/sketch.ino`, `firmware/diagram.json`, dan `firmware/libraries.txt`
   ke tab yang sesuai.
3. Buat file baru `secrets.h` di Wokwi. Salin dari `firmware/secrets.example.h`, lalu isi
   token dan host ThingsBoard milikmu (lihat bagian berikut).
4. Klik **Start**. Serial Monitor harus menampilkan "Menyambung ThingsBoard... berhasil".
5. Atur potensiometer untuk mengubah daya alat, klik PIR (Simulate motion), atur suhu
   DHT22, dan geser slider MQ2.

Jangan membagikan tautan proyek Wokwi yang `secrets.h`-nya masih berisi token asli.

## Konfigurasi ThingsBoard

1. Daftar di ThingsBoard Cloud dan pilih region.
2. Buat device profile `WattWise - Dapur`.
3. Buat device `WattWise-Dapur-01` (dan seterusnya), salin access token tiap device ke
   `SECRET_TB_TOKEN` proyek Wokwi yang sesuai.
4. Impor `thingsboard/dashboard-wattwise.json` melalui menu Dashboards (Import dashboard),
   lalu cek bahwa alias `Semua Dapur` dan `DapurTerpilih` tersambung ke device milikmu.
5. Jalankan simulasi dan pastikan semua key muncul di **Latest telemetry** device.

## Banyak dapur dalam satu dashboard

- Satu dapur = satu ESP32 = satu device ThingsBoard dengan profil yang sama.
- Setiap proyek Wokwi memakai `secrets.h` sendiri: token, `SECRET_DEVICE_ID`, dan
  `SECRET_DEVICE_NAME` harus berbeda antar dapur.
- Alias `Semua Dapur` (tipe device) mengisi halaman Ringkasan. Klik satu baris untuk
  membuka halaman Detail dapur tersebut (alias `DapurTerpilih`).
- Menambah dapur: buat device baru dengan profil yang sama dan isi `secrets.h` baru.

## Telemetri MQTT

Topik: `v1/devices/me/telemetry`. Autentikasi: access token device sebagai username.

| Key | Isi | Interval |
|---|---|---|
| `daya_freezer`, `daya_ricecooker`, `daya_ac`, `daya_total` | Daya (W) | 15 detik |
| `seq`, `t_kirim` | Nomor urut dan waktu kirim (ms) | 15 detik |
| `kwh_freezer`, `kwh_ricecooker`, `kwh_ac` | Energi harian (kWh) | 60 detik |
| `biaya_total` | Biaya hari ini (Rp) | 60 detik |
| `alert`, `r1` sampai `r7` | Status peringatan dan tiap aturan (0 atau 1) | 60 detik |
| `orang`, `tanpa_orang_s` | Status PIR dan lama tanpa gerak (detik) | 60 detik |
| `suhu`, `kelembapan`, `gas` | Suhu (C), kelembapan (%), nilai sensor gas (ADC) | 60 detik |
| `pemanas`, `putus_otomatis` | Status pemanas (1 tersambung, 0 diputus) dan jumlah pemutusan | 60 detik |
| `proyeksi_kwh_bulan`, `proyeksi_biaya_bulan` | Proyeksi bulanan | 60 detik |
| `baseline_kwh_bulan`, `hemat_kwh_bulan`, `hemat_rp_bulan` | Baseline dan penghematan | 60 detik |
| `rekomendasi` | Teks rekomendasi | 60 detik |

## Aturan rekomendasi

| Aturan | Kondisi | Berlaku untuk |
|---|---|---|
| R1 | Alat menyala terus lebih dari 3 jam | Rice cooker, AC |
| R2 | Alat menyala (lebih dari 10 W) di luar jam usaha 07.00-22.00 | Rice cooker, AC |
| R3 | Total daya lebih dari 1.040 W (80% dari 1.300 VA) | Semua alat |
| R4 | Satu alat lebih dari 50% energi harian (setelah total lebih dari 300 Wh) | Semua alat |
| R5 | Alat menyala dan PIR tanpa gerak lebih dari 10 menit | Rice cooker, AC |
| R6 | AC menyala dan suhu ruang di bawah 24 C | AC |
| R7 | Nilai sensor gas melebihi ambang (ADC 3840) | MQ2 |

Semua ambang adalah parameter di bagian atas `sketch.ino`. Beberapa ambang diperkecil
saat pengujian; nilai tersebut dicatat di laporan.

## Pemutusan otomatis pemanas

- Tahap 1 (peringatan): rice cooker menyala dan tanpa gerak lebih dari 10 menit (R5).
- Tahap 2 (pemutusan): tanpa gerak lebih dari 15 menit, relay memutus pemanas, daya
  pemanas menjadi 0 W, buzzer berbunyi, dan alert menampilkan teks `[Aksi]`.
- Pemanas tidak tersambung kembali otomatis saat PIR bergerak. Pemanas hanya tersambung
  kembali setelah tombol reset ditekan (penekanan tombol dianggap ada orang).
- Relay dirancang fail-safe: relay menarik berarti pemanas mendapat listrik, jadi jika
  ESP32 mati pemanas ikut mati.
- Pada simulasi, efek relay dimodelkan di firmware (daya pemanas menjadi 0 W saat diputus).
  Pada perangkat keras asli, relay dipasang seri dengan beban pemanas.

## Pengujian dan keterbatasan

Metode dan hasil uji lengkap ada di laporan (`docs/`), Bab 5. Keterbatasan utama:

- Pengujian memakai simulasi Wokwi, dengan potensiometer sebagai pengganti sensor arus.
- Jam simulasi Wokwi berjalan lebih lambat dari jam server, sehingga latensi tidak dapat
  dihitung dari selisih `t_kirim` pada simulasi.
- PIR hanya mendeteksi gerak; orang yang diam bisa dianggap tidak ada.
- Belum ada uji lapangan jangka panjang dan belum diuji dengan sensor daya serta relay fisik.

## Keamanan

- Token device, host, dan kredensial WiFi disimpan di `secrets.h` yang dikecualikan lewat
  `.gitignore`. Hanya `secrets.example.h` (placeholder) yang ada di repositori.
- Gunakan MQTT dengan TLS (port 8883) untuk penggunaan nyata.
- Sisi tegangan 220 V berbahaya. Perakitan perangkat keras harus diawasi teknisi atau dosen
  dan memakai kotak tertutup serta pengaman (MCB atau sekering).

## Tim

Kelas TI C, D3 Teknik Informatika, Sekolah Vokasi, Universitas Sebelas Maret.

| Nama | NIM | Peran |
|---|---|---|
| Ahmad Faiz Fathurrahman | V3425020 | Perangkat keras dan firmware IoT |
| Arfan Akhdiat | V3425024 | Data, backend, dan rule engine |
| Bala Pradifa Syahda Fulvian | V3425050 | Dashboard dan antarmuka |
| Nabhan Lintang Herwastyo | V3425075 | Dokumentasi, pengujian, dan validasi |