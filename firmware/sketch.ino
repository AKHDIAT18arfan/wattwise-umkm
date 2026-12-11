// =====================================================================
//  WATTWISE UMKM - Sistem monitoring listrik warung makan (ESP32)
//  Versi revisi: pemutusan otomatis pemanas + dukungan banyak device
//  Alur: baca daya -> hitung energi/biaya -> evaluasi aturan R1-R7
//        -> peringatan lokal + pemutusan otomatis pemanas
//        -> kirim ke ThingsBoard (MQTT)
//
//  Rumus yang dipakai (ditandai dengan namanya di komentar):
//  arus dari ADC, daya nyata, daya total, posisi potensiometer,
//  akumulasi energi, energi total, biaya energi, lama pengukuran,
//  daya rata-rata, proyeksi bulanan, biaya proyeksi bulanan,
//  penghematan, baseline, packet loss, dan latensi
// =====================================================================
#include <WiFi.h>
#include <PubSubClient.h>
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <DHT.h>
#include <time.h>
#include <sys/time.h>
#include "secrets.h"   // SSID, host, token, id dan nama device (jangan di-commit)

// ================= PIN & ALAT =================
const int   N = 3;                               // jumlah alat yang dipantau
const char* NAMA[N]    = {"freezer", "ricecooker", "ac"};
const int   PIN_ADC[N] = {34, 35, 32};          // potensiometer = pengganti sensor arus
const float PF[N]      = {0.85, 1.00, 0.85};    // faktor daya tiap alat
const bool  JADWAL[N]  = {false, true, true};   // R1, R2, R5 hanya untuk alat non-kontinu (freezer dikecualikan)
const bool  PEMANAS[N] = {false, true, false};  // alat pemanas yang bisa diputus relay (rice cooker)
const int   IDX_AC     = 2;                     // urutan AC di array (dipakai aturan R6)
const int   PIN_GAS = 33, PIN_PIR = 27, PIN_DHT = 4, PIN_LED = 2, PIN_BUZZER = 25;
const int   PIN_RELAY = 26, PIN_TOMBOL = 13;    // relay pemutus pemanas dan tombol reset (ke GND)

// ================= PARAMETER =================
const uint16_t TB_PORT  = 1883;                  // 8883 + TLS untuk penggunaan nyata
const char*    TB_TOPIC = "v1/devices/me/telemetry";

const float V_NOM = 220.0;     // V, tegangan nominal (dipakai di rumus daya nyata)
const float I_MAX = 6.0;       // A saat potensiometer penuh (dipakai di rumus arus dari ADC)
const float TARIF = 1444.70;   // Rp/kWh (cek tarif terbaru) - dipakai di rumus biaya energi dan biaya proyeksi bulanan

// Ambang aturan (justifikasi: laporan subbab 3.9)
const float AMBANG_ON     = 10.0;      // W, alat dianggap menyala jika P > 10 W
const float BATAS_BEBAN_W = 1040.0;    // R3: 80% x 1300 VA = 0,8 x 1300 = 1040 W (W dianggap setara VA)
const float MIN_TOTAL_WH  = 300.0;     // R4 aktif setelah total energi hari ini melewati ini (Wh)
const float PORSI_DOMINAN = 0.5;       // R4: satu alat > 50% energi
const float SUHU_DINGIN   = 24.0;      // R6: AC menyala dan suhu di bawah ini
const int   AMBANG_GAS    = 3840;      // R7: nilai ADC 0-4095, kalibrasi lewat Serial
unsigned long BATAS_NYALA_S       = 3UL * 3600UL;  // R1: 3 jam = 10800 detik (kecilkan saat uji, catat di laporan)
unsigned long BATAS_TANPA_ORANG_S = 10UL * 60UL;   // R5: peringatan setelah 10 menit = 600 detik (kecilkan saat uji, catat di laporan)
unsigned long BATAS_PUTUS_S       = 15UL * 60UL;   // pemutusan otomatis pemanas setelah 15 menit = 900 detik (kecilkan saat uji, catat di laporan)
const int JAM_BUKA = 7, JAM_TUTUP = 22;            // R2: jam usaha (WIB)
const bool RELAY_AKTIF_HIGH = true;                // ubah ke false jika modul relay aktif saat LOW

// Baseline penghematan: proyeksi kWh/bulan Skenario A (tanpa rekomendasi)
// Rumus baseline: daya rata-rata Skenario A (W) x 24 x 30 / 1000
const float BASELINE_KWH_BULAN = 828.0;  // ILUSTRASI. Ganti dengan hasil ukur Skenario A (boleh beda tiap device)

// ================= OBJEK & VARIABEL =================
WiFiClient espClient;
PubSubClient mqtt(espClient);
Adafruit_SSD1306 oled(128, 64, &Wire, -1);
DHT dht(PIN_DHT, DHT22);

float watt[N], wh[N];                    // watt = daya sesaat (W), wh = energi harian (Wh) per alat
unsigned long onSec[N];                  // lama alat menyala terus-menerus (detik), untuk R1
bool aturan[7];                          // R1..R7
bool normalKini = true;
String rekKini = "Memulai...";
float totalWattKini = 0, totalKwhKini = 0;   // total daya (W) dan total energi hari ini (kWh)
float suhu = 27.0, kelembapan = 60.0;    // nilai awal, diganti saat pembacaan valid
int gasRaw = 0;

bool pemanasAktif = true;                // true = relay tersambung (pemanas dapat listrik), false = diputus otomatis
unsigned long nPutus = 0;                // jumlah pemutusan otomatis sejak perangkat menyala
unsigned long tTombol = 0;               // waktu penekanan tombol terakhir (ms), untuk debounce

unsigned long tTick = 0, tRule = 0, tPower = 0, tEnergi = 0, tOled = 0;   // penanda waktu tiap tugas berkala (ms)
unsigned long nKirim = 0, nGagal = 0, seqDaya = 0, detikHari = 0, nReconnect = 0;
// seqDaya  : nomor urut pesan daya, dipakai menghitung packet loss
// detikHari: lama pengukuran sejak mulai/ganti hari (detik), dipakai di proyeksi (rumus lama pengukuran)
unsigned long tGerak = 0;                // waktu gerak PIR terakhir (ms)
bool orang = false, oledOk = false, waktuValid = false;
int hariIni = -1;
struct tm t = {};

// ================= FUNGSI =================

// Kirim satu pesan JSON ke ThingsBoard dan hitung jumlah terkirim/gagal
bool kirimTelemetri(const String& json) {
  nKirim++;
  bool ok = mqtt.publish(TB_TOPIC, json.c_str());
  if (!ok) nGagal++;
  return ok;
}

// Sambung WiFi (dipanggil lagi otomatis di loop() bila putus)
void sambungWiFi() {
  Serial.print("Menyambung WiFi");
  WiFi.begin(SECRET_WIFI_SSID, SECRET_WIFI_PASS, 6);
  while (WiFi.status() != WL_CONNECTED) { delay(300); Serial.print("."); }
  Serial.println(" terhubung");
}

// Sambung MQTT ke ThingsBoard (dipanggil lagi otomatis bila putus)
void sambungMQTT() {
  static bool pertama = true;
  while (!mqtt.connected()) {
    Serial.print("Menyambung ThingsBoard... ");
    // client id harus unik per device agar dua simulasi tidak saling memutus
    String id = String("wattwise-") + SECRET_DEVICE_ID;
    // username = access token device, password kosong
    if (mqtt.connect(id.c_str(), SECRET_TB_TOKEN, NULL)) {
      if (!pertama) nReconnect++;     // koneksi pertama tidak dihitung sebagai reconnect
      pertama = false;
      Serial.printf("berhasil (reconnect=%lu)\n", nReconnect);
    } else {
      Serial.print("gagal, kode=");
      Serial.println(mqtt.state());   // 5 = token salah/tidak berwenang
      delay(3000);
    }
  }
}

// ---------- PENGUKURAN DAYA ----------
float bacaWatt(int i) {
  int adc = analogRead(PIN_ADC[i]);      // ADC 12-bit: nilai 0 sampai 4095
  float arus = (adc / 4095.0) * I_MAX;   // Rumus arus dari ADC: I = (ADC / 4095) x I_maks. Potensiometer mewakili keluaran sensor arus
  return V_NOM * arus * PF[i];           // Rumus daya nyata: P = V x I x PF
  // Posisi pot dari daya target (rumus posisi potensiometer):
  //   posisi pot (%) = P / (V x PF) / I_MAX x 100
}

// Waktu kirim dalam milidetik sejak 1 Januari 1970 (UTC), untuk uji latensi.
// Catatan: di Wokwi jam simulasi berjalan lebih lambat dari jam server,
// jadi selisihnya tidak valid sebagai latensi.
String epochMs() {
  struct timeval tv;
  gettimeofday(&tv, NULL);
  unsigned long long ms = (unsigned long long)tv.tv_sec * 1000ULL + tv.tv_usec / 1000;
  char buf[24];
  snprintf(buf, sizeof(buf), "%llu", ms);
  return String(buf);
}

// Buzzer: gelombang persegi 1 kHz tanpa tone() (500 us HIGH + 500 us LOW = 1 kHz)
void bip(int durasiMs) {
  unsigned long t0 = millis();
  while (millis() - t0 < (unsigned long)durasiMs) {
    digitalWrite(PIN_BUZZER, HIGH); delayMicroseconds(500);
    digitalWrite(PIN_BUZZER, LOW);  delayMicroseconds(500);
  }
}

// ---------- RELAY PEMUTUS PEMANAS ----------
// tersambung = true -> relay menarik, pemanas mendapat listrik (fail-safe: ESP32 mati, pemanas mati)
void setRelay(bool tersambung) {
  digitalWrite(PIN_RELAY, (tersambung == RELAY_AKTIF_HIGH) ? HIGH : LOW);
}

// Sambungkan kembali pemanas (hanya lewat tombol reset, tidak otomatis saat ada gerak)
void sambungkanPemanas() {
  pemanasAktif = true;
  setRelay(true);
  Serial.println("Pemanas disambungkan kembali (tombol reset)");
}

// Putuskan pemanas: relay lepas, daya pemanas langsung dianggap 0
void putusPemanas() {
  pemanasAktif = false;
  setRelay(false);
  nPutus++;
  for (int i = 0; i < N; i++) if (PEMANAS[i]) watt[i] = 0;
  Serial.println("Pemanas diputus otomatis: tidak ada orang melebihi batas waktu");
  bip(600);
}

// Putus bila ada pemanas menyala dan tidak ada gerak lebih dari BATAS_PUTUS_S
void cekPemutusanOtomatis(unsigned long tanpaOrangS) {
  if (!pemanasAktif) return;
  bool menyala = false;
  for (int i = 0; i < N; i++) if (PEMANAS[i] && watt[i] > AMBANG_ON) menyala = true;
  if (menyala && tanpaOrangS > BATAS_PUTUS_S) putusPemanas();
}

// Baca sensor lingkungan: DHT22 (suhu, kelembapan) dan MQ2 (gas, nilai ADC mentah)
void bacaLingkungan() {
  float s = dht.readTemperature();
  float h = dht.readHumidity();
  if (!isnan(s)) suhu = s;                // abaikan NaN agar JSON tetap valid
  if (!isnan(h)) kelembapan = h;
  gasRaw = analogRead(PIN_GAS);
}

// ---------- MESIN REKOMENDASI (ATURAN R1-R7) ----------
String buatRekomendasi(unsigned long tanpaOrangS) {
  for (int k = 0; k < 7; k++) aturan[k] = false;   // reset semua aturan tiap evaluasi
  String r = "";
  float total = 0, totalWh = 0, bebanJadwal = 0;
  for (int i = 0; i < N; i++) {
    total += watt[i]; totalWh += wh[i];             // Rumus daya total; total energi harian (Wh)
    if (JADWAL[i]) bebanJadwal += watt[i];          // daya rice cooker + AC saja (untuk R5)
  }

  for (int i = 0; i < N; i++) {
    // R1: alat (rice cooker/AC) menyala terus lebih dari BATAS_NYALA_S detik
    if (JADWAL[i] && onSec[i] > BATAS_NYALA_S) {
      aturan[0] = true;
      r += String("[R1] ") + NAMA[i] + " menyala terus-menerus melebihi batas durasi; beri jeda atau matikan. ";
    }
    // R2: alat menyala (P > 10 W) di luar jam usaha (hanya bila jam NTP valid)
    if (JADWAL[i] && waktuValid && (t.tm_hour < JAM_BUKA || t.tm_hour >= JAM_TUTUP) && watt[i] > AMBANG_ON) {
      aturan[1] = true;
      r += String("[R2] ") + NAMA[i] + " menyala di luar jam usaha; matikan. ";
    }
    // R4: porsi energi alat = wh[i] / totalWh. Aktif bila > 50% dan total energi > 300 Wh.
    if (totalWh > MIN_TOTAL_WH && wh[i] / totalWh > PORSI_DOMINAN) {
      aturan[3] = true;
      r += String("[R4] ") + NAMA[i] + " menyumbang lebih dari separuh energi hari ini; prioritaskan penghematan di alat ini. ";
    }
  }
  // R3: beban gabungan > 80% daya terpasang (1040 W)
  if (total > BATAS_BEBAN_W) {
    aturan[2] = true;
    r += "[R3] Beban gabungan melebihi 80% daya terpasang; nyalakan alat bergantian. ";
  }
  // R5: rice cooker/AC menyala (> 10 W) dan tidak ada gerak lebih dari batas waktu (tahap peringatan)
  if (bebanJadwal > AMBANG_ON && tanpaOrangS > BATAS_TANPA_ORANG_S) {
    aturan[4] = true;
    r += "[R5] Alat menyala tetapi tidak ada orang terdeteksi melebihi batas waktu; matikan alat yang tidak dipakai. ";
  }
  // R6: AC menyala (> 10 W) dan suhu ruang di bawah 24 C (pendinginan berlebih)
  if (watt[IDX_AC] > AMBANG_ON && suhu < SUHU_DINGIN) {
    aturan[5] = true;
    r += "[R6] AC menyala dan ruangan sudah dingin; naikkan setelan suhu AC. ";
  }
  // R7: nilai sensor gas (ADC) melebihi ambang (peringatan keselamatan, bukan penghematan)
  if (gasRaw > AMBANG_GAS) {
    aturan[6] = true;
    r += "[R7] Kadar gas terdeteksi tinggi; periksa kompor dan tabung gas. ";
  }
  // Aksi otomatis: pemanas sedang diputus, alert bertahan sampai tombol reset ditekan
  if (!pemanasAktif) {
    r += "[Aksi] Pemanas diputus otomatis karena tidak ada orang; tekan tombol reset setelah ada orang di dapur. ";
  }
  if (r == "") r = "Normal: tidak ada pemborosan terdeteksi.";
  return r;   // jangan memakai tanda kutip ganda di teks (agar JSON valid)
}

// Tampilan lokal di OLED (tetap jalan walau internet putus)
void updateOled() {
  if (!oledOk) return;
  oled.clearDisplay();
  oled.setTextSize(1);
  oled.setTextColor(SSD1306_WHITE);
  oled.setCursor(0, 0);
  oled.println(SECRET_DEVICE_NAME);
  oled.print("Daya  : "); oled.print(totalWattKini, 0); oled.println(" W");
  oled.print("Energi: "); oled.print(totalKwhKini, 3); oled.println(" kWh");
  oled.print("Biaya : Rp"); oled.println(totalKwhKini * TARIF, 0);   // Rumus biaya energi: Biaya = E (kWh) x Tarif
  oled.print("T:"); oled.print(suhu, 1); oled.print("C H:"); oled.print(kelembapan, 0);
  oled.print("% Org:"); oled.println(orang ? "ada" : "tdk");
  oled.print("Gas   : "); oled.println(gasRaw);
  oled.print("Alert : ");
  if (normalKini) {
    oled.println("-");
  } else {
    for (int k = 0; k < 7; k++) if (aturan[k]) { oled.print("R"); oled.print(k + 1); oled.print(" "); }
    if (!pemanasAktif) oled.print("A");
    oled.println();
  }
  oled.print(mqtt.connected() ? "TB:on " : "TB:off ");
  oled.print("Pemanas:"); oled.print(pemanasAktif ? "ON" : "PUTUS");
  oled.display();
}

// ================= SETUP & LOOP =================
void setup() {
  Serial.begin(115200);
  pinMode(PIN_LED, OUTPUT);
  pinMode(PIN_BUZZER, OUTPUT);
  pinMode(PIN_PIR, INPUT);
  pinMode(PIN_RELAY, OUTPUT);
  pinMode(PIN_TOMBOL, INPUT_PULLUP);         // tombol ke GND: LOW saat ditekan
  setRelay(true);                            // awal: pemanas tersambung
  analogReadResolution(12);                  // ADC 12-bit (0-4095), sesuai pembagi di rumus arus dari ADC
  dht.begin();
  Wire.begin(21, 22);
  oledOk = oled.begin(SSD1306_SWITCHCAPVCC, 0x3C);
  tGerak = millis();                         // anggap ada orang saat perangkat menyala
  sambungWiFi();
  configTime(7 * 3600, 0, "pool.ntp.org");   // WIB (UTC+7): offset 7 x 3600 detik
  mqtt.setServer(SECRET_TB_HOST, TB_PORT);
  mqtt.setBufferSize(2048);                  // JSON rekomendasi bisa panjang
}

void loop() {
  // ---- jaga koneksi (sambung ulang otomatis) ----
  if (WiFi.status() != WL_CONNECTED) sambungWiFi();
  if (!mqtt.connected()) sambungMQTT();
  mqtt.loop();

  // ---- baca PIR tiap putaran loop ----
  unsigned long now = millis();
  orang = digitalRead(PIN_PIR) == HIGH;
  if (orang) tGerak = now;                              // ada gerak: catat waktunya
  unsigned long tanpaOrangS = (now - tGerak) / 1000;    // lama tanpa gerak (detik)

  // ---- tombol reset: menekan tombol dianggap ada orang, pemanas disambung kembali ----
  if (digitalRead(PIN_TOMBOL) == LOW && now - tTombol > 500) {
    tTombol = now;
    tGerak = now;
    if (!pemanasAktif) sambungkanPemanas();
  }

  // ---- tiap 1 detik: waktu, baca daya, akumulasi energi ----
  if (now - tTick >= 1000) {
    tTick = now;
    waktuValid = getLocalTime(&t, 0);
    if (waktuValid && t.tm_mday != hariIni) {     // ganti hari: reset akumulasi harian
      hariIni = t.tm_mday;
      for (int i = 0; i < N; i++) { wh[i] = 0; onSec[i] = 0; }
      detikHari = 0;
    }
    totalWattKini = 0; totalKwhKini = 0;          // dihitung ulang dari awal tiap detik
    for (int i = 0; i < N; i++) {
      // pemanas yang diputus relay: daya 0 walau potensiometer masih diputar
      watt[i] = (PEMANAS[i] && !pemanasAktif) ? 0 : bacaWatt(i);
      wh[i] += watt[i] / 3600.0;                  // Rumus akumulasi energi: Wh += P x dt / 3600, dt = 1 detik
      onSec[i] = (watt[i] > AMBANG_ON) ? onSec[i] + 1 : 0;   // hitung detik menyala; reset ke 0 bila mati
      totalWattKini += watt[i];                   // Rumus daya total
      totalKwhKini  += wh[i] / 1000.0;            // Rumus energi total: jumlah Wh semua alat / 1000
    }
    detikHari++;                                  // Rumus lama pengukuran
  }

  // ---- tiap 5 detik: sensor lingkungan, pemutusan otomatis, aturan, buzzer ----
  if (now - tRule >= 5000) {
    tRule = now;
    bacaLingkungan();
    cekPemutusanOtomatis(tanpaOrangS);            // dicek sebelum rekomendasi agar teks [Aksi] langsung muncul
    String rekBaru = buatRekomendasi(tanpaOrangS);
    bool normalBaru = rekBaru.startsWith("Normal");
    if (aturan[6]) bip(200);                      // gas: bunyi berulang selama terdeteksi
    else if (normalKini && !normalBaru) bip(300); // transisi normal -> alert
    normalKini = normalBaru;
    rekKini = rekBaru;
    digitalWrite(PIN_LED, normalKini ? LOW : HIGH);   // LED menyala selama ada alert
  }

  // ---- tiap 2 detik: layar OLED ----
  if (now - tOled >= 2000) { tOled = now; updateOled(); }

  // ---- tiap 15 detik: kirim daya (+ seq dan t_kirim untuk uji packet loss dan latensi) ----
  if (now - tPower >= 15000) {
    tPower = now;
    String j = "{";
    for (int i = 0; i < N; i++) {
      j += "\"daya_"; j += NAMA[i]; j += "\":"; j += String(watt[i], 1); j += ",";
    }
    j += "\"daya_total\":"; j += String(totalWattKini, 1);
    j += ",\"seq\":"; j += String(++seqDaya);     // Packet loss = (seq_maks - seq_min + 1 - jumlah baris diterima) / (seq_maks - seq_min + 1) x 100
    if (waktuValid) { j += ",\"t_kirim\":"; j += epochMs(); }   // Rumus latensi: t_terima - t_kirim
    j += "}";
    kirimTelemetri(j);
    Serial.printf("[%s] Daya (W): %.0f | %.0f | %.0f  total=%.0f | gas=%d suhu=%.1f | pemanas=%s\n",
                  SECRET_DEVICE_NAME, watt[0], watt[1], watt[2], totalWattKini, gasRaw, suhu,
                  pemanasAktif ? "ON" : "PUTUS");
  }

  // ---- tiap 60 detik: kirim energi, biaya, aturan, lingkungan, proyeksi, penghematan, status pemanas ----
  if (now - tEnergi >= 60000) {
    tEnergi = now;
    String j = "{";
    for (int i = 0; i < N; i++) {
      j += "\"kwh_"; j += NAMA[i]; j += "\":"; j += String(wh[i] / 1000.0, 3); j += ",";   // energi per alat (kWh) = Wh / 1000
    }
    j += "\"biaya_total\":"; j += String(totalKwhKini * TARIF, 0);   // Rumus biaya energi: Biaya (Rp) = E (kWh) x Tarif
    j += ",\"alert\":"; j += (normalKini ? "0" : "1");
    for (int k = 0; k < 7; k++) { j += ",\"r"; j += String(k + 1); j += "\":"; j += (aturan[k] ? "1" : "0"); }   // r1..r7: 0/1, dasar hitung TP, FP, FN
    j += ",\"orang\":"; j += (orang ? "1" : "0");
    j += ",\"tanpa_orang_s\":"; j += String(tanpaOrangS);
    j += ",\"suhu\":"; j += String(suhu, 1);
    j += ",\"kelembapan\":"; j += String(kelembapan, 0);
    j += ",\"gas\":"; j += String(gasRaw);
    j += ",\"pemanas\":"; j += (pemanasAktif ? "1" : "0");           // 1 = tersambung, 0 = diputus otomatis
    j += ",\"putus_otomatis\":"; j += String(nPutus);                // jumlah pemutusan otomatis

    // ---------- PROYEKSI BULANAN DAN PENGHEMATAN ----------
    // proyeksi bulanan = daya rata-rata x 24 jam x 30 hari (asumsi pola pemakaian tetap)
    float jamBerjalan = detikHari / 3600.0;                                              // Rumus lama pengukuran (jam)
    float rata2W = (detikHari >= 60) ? (totalKwhKini * 1000.0) / jamBerjalan : 0;        // Rumus daya rata-rata: total Wh / jam
    float proyKwh = rata2W / 1000.0 * 24.0 * 30.0;                                       // Rumus proyeksi bulanan: (W / 1000) x 24 x 30
    float hemat   = BASELINE_KWH_BULAN - proyKwh;     // Rumus penghematan: baseline - proyeksi (negatif = lebih boros)
    j += ",\"proyeksi_kwh_bulan\":";   j += String(proyKwh, 1);
    j += ",\"proyeksi_biaya_bulan\":"; j += String(proyKwh * TARIF, 0);                  // Rumus biaya proyeksi bulanan: kWh x Tarif
    j += ",\"baseline_kwh_bulan\":";   j += String(BASELINE_KWH_BULAN, 1);
    j += ",\"hemat_kwh_bulan\":";      j += String(hemat, 1);
    j += ",\"hemat_rp_bulan\":";       j += String(hemat * TARIF, 0);                    // Rumus penghematan rupiah: hemat kWh x Tarif

    j += ",\"rekomendasi\":\""; j += rekKini; j += "\"}";
    kirimTelemetri(j);
    Serial.println(rekKini);
    Serial.printf("Total pesan terkirim=%lu, gagal=%lu, reconnect=%lu, putus otomatis=%lu\n",
                  nKirim, nGagal, nReconnect, nPutus);
  }
}