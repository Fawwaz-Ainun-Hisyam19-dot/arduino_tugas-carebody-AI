#include <WiFi.h>
#include <WebServer.h>
#include <time.h>
#include <LittleFS.h>

// =================================
// 1. PENGATURAN WIFI
// =================================

const char* ssid = "kontrakanAlim";
const char* password = "11223344";

// Jika Wi-Fi utama gagal, ESP32 membuat hotspot sendiri.
const char* apName = "CareBoard-ESP32";
const char* apPassword = "Care12345";

// =================================
// 2. PENGATURAN PIN
// =================================

const int LED_PIN = 18;
const int BUZZER_PIN = 19;

WebServer server(80);

// =================================
// 3. DATA PESAN
// =================================

String latestNeed = "Belum ada pesan";
String latestDate = "Belum ada pesan";
String latestTime = "-";
unsigned long totalMessages = 0;
unsigned long lastMessageMillis = 0;

// Identitas pasien untuk prototipe satu pasien.
// Gunakan ID anonim untuk dataset; nama dapat diubah sesuai kebutuhan demonstrasi.
const char* PATIENT_ID = "P001";
const char* PATIENT_NAME = "Aflah";

// Riwayat disimpan di flash ESP32 dalam format CSV.
const char* HISTORY_FILE = "/careboard_history.csv";
bool storageReady = false;
bool latestTimeSynced = false;
bool latestLogSaved = false;

// Zona waktu Indonesia Barat (UTC+7).
// Format POSIX menggunakan tanda negatif untuk zona UTC+7.
const char* TIME_ZONE_INFO = "WIB-7";

// Mengambil tanggal dan waktu lokal setelah ESP32 tersinkronisasi dengan NTP.
bool getCurrentDateTime(String &dateValue, String &timeValue) {
  struct tm timeInfo;
  if (!getLocalTime(&timeInfo, 100)) {
    return false;
  }

  // Menolak waktu default yang belum tersinkronisasi.
  if (timeInfo.tm_year < (2024 - 1900)) {
    return false;
  }

  char dateBuffer[11];
  char timeBuffer[9];
  strftime(dateBuffer, sizeof(dateBuffer), "%Y-%m-%d", &timeInfo);
  strftime(timeBuffer, sizeof(timeBuffer), "%H:%M:%S", &timeInfo);

  dateValue = String(dateBuffer);
  timeValue = String(timeBuffer);
  return true;
}

// Sinkronisasi jam ESP32 melalui server NTP.
void syncClockFromNTP() {
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("Wi-Fi tanpa internet/station: waktu NTP belum tersedia.");
    return;
  }

  configTzTime(
    TIME_ZONE_INFO,
    "id.pool.ntp.org",
    "pool.ntp.org",
    "time.google.com"
  );

  Serial.println("Menyinkronkan tanggal dan waktu melalui NTP...");

  String dateValue;
  String timeValue;
  for (int attempt = 0; attempt < 20; attempt++) {
    if (getCurrentDateTime(dateValue, timeValue)) {
      Serial.println("Waktu berhasil disinkronkan.");
      Serial.println("Tanggal: " + dateValue);
      Serial.println("Jam WIB: " + timeValue);
      return;
    }
    delay(500);
  }

  Serial.println("Peringatan: sinkronisasi NTP belum berhasil.");
  Serial.println("Periksa koneksi internet Wi-Fi.");
}

// Membaca jumlah dan pesan terakhir dari CSV agar riwayat tetap ada setelah restart.
void loadHistoryMetadata() {
  if (!storageReady || !LittleFS.exists(HISTORY_FILE)) {
    return;
  }

  File file = LittleFS.open(HISTORY_FILE, FILE_READ);
  if (!file) {
    Serial.println("Gagal membaca file riwayat.");
    return;
  }

  totalMessages = 0;
  while (file.available()) {
    String line = file.readStringUntil('\n');
    line.trim();

    if (line.length() == 0 || line.startsWith("event_no,")) {
      continue;
    }

    int commas[6];
    int searchFrom = 0;
    bool validLine = true;
    for (int i = 0; i < 6; i++) {
      commas[i] = line.indexOf(',', searchFrom);
      if (commas[i] < 0) {
        validLine = false;
        break;
      }
      searchFrom = commas[i] + 1;
    }

    if (!validLine) {
      continue;
    }

    totalMessages++;
    latestNeed = line.substring(commas[2] + 1, commas[3]);
    latestDate = line.substring(commas[3] + 1, commas[4]);
    latestTime = line.substring(commas[4] + 1, commas[5]);
    latestTimeSynced = (latestDate != "BELUM_TERSINKRON");
  }

  file.close();
  Serial.println("Jumlah riwayat tersimpan: " + String(totalMessages));
}

// Menyiapkan penyimpanan dan membuat header CSV jika file belum ada.
void initializeHistoryStorage() {
  storageReady = LittleFS.begin(true);
  if (!storageReady) {
    Serial.println("LittleFS tidak dapat dibuka. Riwayat CSV tidak akan tersimpan.");
    Serial.println("Periksa pengaturan Partition Scheme ESP32 di Arduino IDE.");
    return;
  }

  if (!LittleFS.exists(HISTORY_FILE)) {
    File file = LittleFS.open(HISTORY_FILE, FILE_WRITE);
    if (!file) {
      Serial.println("Gagal membuat file riwayat CSV.");
      storageReady = false;
      return;
    }
    file.println("event_no,patient_id,patient_name,need,date,time,timezone");
    file.close();
  }

  loadHistoryMetadata();
  Serial.println("Penyimpanan riwayat CSV siap.");
}

// Menambahkan satu interaksi pasien ke file CSV.
bool appendHistoryToCSV(
  unsigned long eventNumber,
  const String &need,
  const String &dateValue,
  const String &timeValue,
  bool timeIsSynced
) {
  if (!storageReady) {
    return false;
  }

  File file = LittleFS.open(HISTORY_FILE, FILE_APPEND);
  if (!file) {
    Serial.println("Gagal membuka CSV untuk menambahkan riwayat.");
    return false;
  }

  const char* timezoneLabel = timeIsSynced ? "WIB" : "BELUM_SINKRON";
  file.print(String(eventNumber));
  file.print(",");
  file.print(PATIENT_ID);
  file.print(",");
  file.print(PATIENT_NAME);
  file.print(",");
  file.print(need);
  file.print(",");
  file.print(dateValue);
  file.print(",");
  file.print(timeValue);
  file.print(",");
  file.println(timezoneLabel);

  bool writeSuccess = (file.getWriteError() == 0);
  file.close();
  return writeSuccess;
}

// Mengunduh seluruh riwayat interaksi untuk diolah menjadi dataset AI.
void handleDownloadHistory() {
  if (!storageReady || !LittleFS.exists(HISTORY_FILE)) {
    server.send(503, "text/plain", "Penyimpanan riwayat belum tersedia.");
    return;
  }

  File file = LittleFS.open(HISTORY_FILE, FILE_READ);
  if (!file) {
    server.send(500, "text/plain", "Gagal membuka file riwayat.");
    return;
  }

  server.sendHeader(
    "Content-Disposition",
    "attachment; filename=careboard_history.csv"
  );
  server.streamFile(file, "text/csv");
  file.close();
}

// =================================
// 4. HALAMAN PASIEN
// =================================

const char patientPage[] PROGMEM = R"HTML(
<!DOCTYPE html>
<html lang="id">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>CareBoard AI - Pasien</title>

<style>
body {
  font-family: Arial, sans-serif;
  background: #eef4ff;
  text-align: center;
  padding: 20px;
}
.container {
  max-width: 420px;
  margin: auto;
  background: white;
  padding: 20px;
  border-radius: 18px;
}
h2 { color: #1556a8; }
.grid {
  display: grid;
  grid-template-columns: 1fr 1fr;
  gap: 12px;
}
button {
  border: none;
  padding: 22px 8px;
  border-radius: 12px;
  background: #1674e8;
  color: white;
  font-size: 17px;
  font-weight: bold;
  cursor: pointer;
}
button:active { opacity: 0.7; }
#status {
  margin-top: 20px;
  font-weight: bold;
  color: #16834a;
}
</style>
</head>

<body>
<div class="container">
  <h2>CareBoard AI</h2>
  <p>Pilih kebutuhan Anda:</p>

  <div class="grid">
    <button onclick="sendNeed('Haus')">💧<br>Haus</button>
    <button onclick="sendNeed('Lapar')">🍽️<br>Lapar</button>
    <button onclick="sendNeed('Sakit')">🩹<br>Sakit</button>
    <button onclick="sendNeed('Toilet')">🚻<br>Toilet</button>
    <button onclick="sendNeed('Butuh Bantuan')">
      🤝<br>Bantuan
    </button>
    <button onclick="sendNeed('Panggil Perawat')">
      🩺<br>Panggil Perawat
    </button>
  </div>

  <p id="status">Belum ada pesan dikirim.</p>
  <a href="/monitor">Dashboard Perawat</a>
</div>

<script>
async function sendNeed(need) {
  const status = document.getElementById("status");
  status.innerText = "Mengirim pesan...";

  try {
    const response = await fetch(
      "/send?need=" + encodeURIComponent(need)
    );

    const data = await response.json();

    status.innerText = data.ok
      ? (data.saved
          ? "Pesan terkirim dan riwayat tersimpan: " + data.need
          : "Pesan terkirim, tetapi riwayat belum tersimpan: " + data.need)
      : "Pesan gagal dikirim.";

  } catch (error) {
    status.innerText = "Koneksi gagal. Periksa Wi-Fi.";
  }
}
</script>
</body>
</html>
)HTML";

// =================================
// 5. HALAMAN DASHBOARD PERAWAT
// =================================


const char monitorPage[] PROGMEM = R"HTML(
<!DOCTYPE html>
<html lang="id">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>CareBoard AI - Dashboard Perawat</title>

<style>
* {
  box-sizing: border-box;
}

body {
  margin: 0;
  padding: 20px;
  font-family: Arial, sans-serif;
  background: #eef4fb;
  color: #1e293b;
}

.container {
  max-width: 850px;
  margin: 20px auto;
}

.header {
  background: #1756a5;
  color: white;
  padding: 22px;
  border-radius: 14px 14px 0 0;
}

.header h1 {
  margin: 0 0 6px;
  font-size: 25px;
}

.header p {
  margin: 0;
  opacity: 0.9;
}

.card {
  background: white;
  padding: 24px;
  border-radius: 0 0 14px 14px;
  box-shadow: 0 5px 20px rgba(0,0,0,0.06);
}

.section-title {
  font-size: 19px;
  margin-top: 0;
}

.patient {
  display: flex;
  align-items: center;
  gap: 15px;
  background: #eff6ff;
  padding: 16px;
  border-radius: 12px;
}

.avatar {
  width: 55px;
  height: 55px;
  background: #dbeafe;
  color: #1756a5;
  border-radius: 50%;
  display: grid;
  place-items: center;
  font-size: 26px;
}

.patient h3 {
  margin: 0 0 5px;
}

.patient p {
  margin: 0;
  color: #64748b;
  font-size: 13px;
}

.request {
  margin-top: 20px;
  padding: 22px;
  border: 1px solid #dbeafe;
  border-radius: 12px;
}

.label {
  color: #64748b;
  font-size: 12px;
  font-weight: bold;
  letter-spacing: 1px;
}

.need {
  color: #1756a5;
  font-size: 29px;
  font-weight: bold;
  margin: 12px 0;
}

.status {
  display: inline-block;
  padding: 7px 12px;
  border-radius: 20px;
  background: #fef3c7;
  color: #92400e;
  font-size: 12px;
  font-weight: bold;
}

.stats {
  display: grid;
  grid-template-columns: 1fr 1fr;
  gap: 15px;
  margin-top: 20px;
}

.stat {
  background: #f8fafc;
  padding: 18px;
  border-radius: 10px;
}

.stat p {
  color: #64748b;
  margin: 0 0 8px;
  font-size: 13px;
}

.stat strong {
  font-size: 23px;
}

button {
  width: 100%;
  padding: 14px;
  margin-top: 20px;
  border: none;
  border-radius: 9px;
  background: #1756a5;
  color: white;
  font-size: 15px;
  font-weight: bold;
  cursor: pointer;
}

button:hover {
  background: #10427f;
}

#voiceStatus {
  color: #64748b;
  font-size: 13px;
  text-align: center;
}

@media(max-width: 550px) {
  body { padding: 10px; }
  .stats { grid-template-columns: 1fr; }
  .need { font-size: 23px; }
}
</style>
</head>

<body>

<div class="container">

  <div class="header">
    <h1>CareBoard AI</h1>
    <p>Dashboard Pemantauan Kebutuhan Pasien</p>
  </div>

  <div class="card">

    <h2 class="section-title">
      Notifikasi Pasien Terbaru
    </h2>

    <div class="patient">
      <div class="avatar">👤</div>

      <div>
        <h3 id="patientName">Aflah</h3>
        <p>Pasien Terdaftar</p>
      </div>
    </div>

    <div class="request">

      <div class="label">
        KEBUTUHAN PASIEN
      </div>

      <div class="need" id="need">
        Belum ada pesan
      </div>

      <span class="status" id="requestStatus">
        Menunggu pesan
      </span>

      <p id="category" style="color:#64748b;">
        Kategori: -
      </p>

      <div style="margin-top:18px;padding:14px;background:#f8fafc;border-radius:10px;">
        <div class="label">TANGGAL PANGGILAN</div>
        <strong id="eventDate" style="display:block;margin:7px 0 12px;">Belum ada pesan</strong>
        <div class="label">JAM PANGGILAN (WIB)</div>
        <strong id="eventTime" style="display:block;margin-top:7px;font-size:22px;">-</strong>
        <p id="timeSyncStatus" style="font-size:12px;color:#64748b;margin-bottom:0;">
          Menunggu sinkronisasi waktu...
        </p>
        <p id="storageStatus" style="font-size:12px;color:#64748b;margin-bottom:0;">
          Memeriksa penyimpanan riwayat...
        </p>
      </div>

      <p>
        Waktu sejak pesan diterima:
        <strong id="age">-</strong>
      </p>

    </div>

    <div class="stats">

      <div class="stat">
        <p>Total pesan diterima</p>
        <strong id="count">0</strong>
      </div>

      <div class="stat">
        <p>Status koneksi perangkat</p>
        <strong style="color:#16a34a;">
          Online
        </strong>
      </div>

    </div>

    <button onclick="enableVoice()">
      Aktifkan Notifikasi Suara
    </button>

    <p id="voiceStatus">
      Suara belum diaktifkan.
    </p>

    <a href="/download" style="display:block;text-align:center;margin-top:18px;color:#1756a5;font-weight:bold;">
      Unduh Riwayat Pasien (CSV)
    </a>

  </div>
</div>

<script>

// Nama pasien diambil dari data ESP32 agar sama dengan catatan CSV.
let patientName = "Aflah";

let lastCount = 0;
let voiceEnabled = false;

// Mengubah kategori menjadi pesan yang mudah dipahami
function formatNeed(need) {

  const labels = {
    "Haus": "Butuh Air Minum",
    "Lapar": "Membutuhkan Makanan",
    "Sakit": "Merasa Sakit",
    "Toilet": "Ingin ke Toilet",
    "Butuh Bantuan": "Membutuhkan Bantuan",
    "Panggil Perawat": "Memanggil Perawat"
  };

  return labels[need] || need;
}

// Membaca pesan menggunakan suara browser
function speakMessage(need) {

  if (!voiceEnabled) return;

  const message =
    "Pesan dari pasien " +
    patientName +
    ". " +
    formatNeed(need);

  const speech = new SpeechSynthesisUtterance(message);

  speech.lang = "id-ID";
  speech.rate = 0.9;

  speechSynthesis.cancel();
  speechSynthesis.speak(speech);
}

// Mengaktifkan suara
function enableVoice() {

  voiceEnabled = true;

  const speech = new SpeechSynthesisUtterance(
    "Notifikasi CareBoard aktif"
  );

  speech.lang = "id-ID";
  speechSynthesis.speak(speech);

  document.getElementById("voiceStatus").innerText =
    "Notifikasi suara aktif.";
}

// Memperbarui dashboard
async function refreshDashboard() {

  try {

    const response = await fetch("/status");
    const data = await response.json();

    const displayNeed = formatNeed(data.need);
    patientName = data.patient || "Aflah";

    document.getElementById("patientName").innerText =
      patientName;

    document.getElementById("need").innerText =
      displayNeed;

    document.getElementById("count").innerText =
      data.count;

    document.getElementById("age").innerText =
      (data.count > 0 && data.ageAvailable) ? data.age + " detik" : "-";

    document.getElementById("eventDate").innerText =
      data.date || "-";

    document.getElementById("eventTime").innerText =
      data.time || "-";

    let syncMessage = "";
    if (!data.clockAvailable) {
      syncMessage = "PERINGATAN: jam ESP32 belum tersinkronisasi. Periksa internet Wi-Fi.";
    } else if (data.count > 0 && !data.timeSynced) {
      syncMessage = "Pesan terakhir tercatat sebelum waktu berhasil tersinkronisasi.";
    } else {
      syncMessage = "Jam perangkat tersinkronisasi otomatis melalui NTP (WIB).";
    }

    document.getElementById("timeSyncStatus").innerText = syncMessage;
    document.getElementById("timeSyncStatus").style.color =
      data.clockAvailable ? "#15803d" : "#b45309";

    document.getElementById("storageStatus").innerText =
      data.storageReady
        ? "Penyimpanan riwayat aktif. Setiap panggilan dicatat ke CSV."
        : "PERINGATAN: penyimpanan riwayat belum aktif; data tidak dapat diunduh.";

    document.getElementById("storageStatus").style.color =
      data.storageReady ? "#15803d" : "#b45309";

    document.getElementById("requestStatus").innerText =
      data.count > 0 ? "Perlu Ditindaklanjuti" : "Menunggu pesan";

    document.getElementById("category").innerText =
      "Kategori: " + data.need;

    // Suara hanya diputar ketika ada pesan baru
    if (
      lastCount > 0 &&
      data.count > lastCount
    ) {
      speakMessage(data.need);
    }

    lastCount = data.count;

  } catch (error) {

    document.getElementById("requestStatus").innerText =
      "Koneksi terputus";

  }
}

// Memperbarui data setiap 1,5 detik
setInterval(refreshDashboard, 1500);

refreshDashboard();

</script>

</body>
</html>
)HTML";


// =================================
// 6. FUNGSI NOTIFIKASI
// =================================


void notifyPatientMessage() {
  for (int i = 0; i < 2; i++) {

    // LED menyala dan buzzer berbunyi
    digitalWrite(LED_PIN, HIGH);
    tone(BUZZER_PIN, 2000, 200);

    delay(250);

    // LED mati dan buzzer berhenti
    digitalWrite(LED_PIN, LOW);
    noTone(BUZZER_PIN);

    delay(150);
  }
}

// =================================
// 7. VALIDASI PESAN
// =================================

bool validNeed(String need) {
  return (
    need == "Haus" ||
    need == "Lapar" ||
    need == "Sakit" ||
    need == "Toilet" ||
    need == "Butuh Bantuan" ||
    need == "Panggil Perawat"
  );
}

// =================================
// 8. MENERIMA PESAN PASIEN
// =================================

void handleSend() {

  if (!server.hasArg("need")) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"missing_need\"}");
    return;
  }

  String need = server.arg("need");

  if (!validNeed(need)) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"invalid_need\"}");
    return;
  }

  // Ambil waktu lokal dari jam ESP32 yang disinkronkan melalui NTP.
  String dateValue;
  String timeValue;
  bool timeIsSynced = getCurrentDateTime(dateValue, timeValue);

  if (!timeIsSynced) {
    dateValue = "BELUM_TERSINKRON";
    timeValue = "BELUM_TERSINKRON";
  }

  latestNeed = need;
  latestDate = dateValue;
  latestTime = timeValue;
  latestTimeSynced = timeIsSynced;
  lastMessageMillis = millis();

  unsigned long nextEventNumber = totalMessages + 1;
  latestLogSaved = appendHistoryToCSV(
    nextEventNumber,
    latestNeed,
    latestDate,
    latestTime,
    latestTimeSynced
  );
  totalMessages = nextEventNumber;

  notifyPatientMessage();

  String response =
    "{\"ok\":true,\"need\":\"" + latestNeed +
    "\",\"count\":" + String(totalMessages) +
    ",\"date\":\"" + latestDate +
    "\",\"time\":\"" + latestTime +
    "\",\"timeSynced\":" + String(latestTimeSynced ? "true" : "false") +
    ",\"saved\":" + String(latestLogSaved ? "true" : "false") + "}";

  server.send(200, "application/json", response);

  Serial.println("Pesan pasien: " + latestNeed);
  Serial.println("Tanggal: " + latestDate);
  Serial.println("Jam WIB: " + latestTime);
  Serial.println("Riwayat CSV: " + String(latestLogSaved ? "TERSIMPAN" : "GAGAL"));
}

// =================================
// 9. DATA UNTUK DASHBOARD
// =================================

void handleStatus() {

  unsigned long age = 0;
  bool ageAvailable = (lastMessageMillis > 0);

  if (ageAvailable) {
    age = (millis() - lastMessageMillis) / 1000;
  }

  // Periksa apakah waktu NTP sudah tersedia saat dashboard meminta status.
  String checkDate;
  String checkTime;
  bool clockCurrentlySynced = getCurrentDateTime(checkDate, checkTime);

  String response =
    "{\"patient\":\"" + String(PATIENT_NAME) +
    "\",\"need\":\"" + latestNeed +
    "\",\"count\":" + String(totalMessages) +
    ",\"age\":" + String(age) +
    ",\"ageAvailable\":" + String(ageAvailable ? "true" : "false") +
    ",\"date\":\"" + latestDate +
    "\",\"time\":\"" + latestTime +
    "\",\"timeSynced\":" + String(latestTimeSynced ? "true" : "false") +
    ",\"clockAvailable\":" + String(clockCurrentlySynced ? "true" : "false") +
    ",\"storageReady\":" + String(storageReady ? "true" : "false") +
    ",\"logSaved\":" + String(latestLogSaved ? "true" : "false") + "}";

  server.send(200, "application/json", response);
}

// =================================
// 10. SETUP
// =================================

void setup() {

  Serial.begin(115200);

  initializeHistoryStorage();

  pinMode(LED_PIN, OUTPUT);
  pinMode(BUZZER_PIN, OUTPUT);

  digitalWrite(LED_PIN, LOW);
  digitalWrite(BUZZER_PIN, LOW);

  Serial.println();
  Serial.println("Memulai CareBoard AI...");

  WiFi.mode(WIFI_STA);
  WiFi.begin(ssid, password);

  Serial.print("Menghubungkan Wi-Fi");

  unsigned long startAttempt = millis();

  while (
    WiFi.status() != WL_CONNECTED &&
    millis() - startAttempt < 15000
  ) {
    delay(500);
    Serial.print(".");
  }

  if (WiFi.status() == WL_CONNECTED) {

    Serial.println();
    Serial.println("Wi-Fi berhasil terhubung.");

    Serial.print("Alamat ESP32: ");
    Serial.println(WiFi.localIP());

    // Sinkronkan tanggal dan jam dari internet menggunakan NTP.
    syncClockFromNTP();

  } else {

    Serial.println();
    Serial.println("Wi-Fi utama gagal.");
    Serial.println("Membuat hotspot CareBoard...");

    WiFi.disconnect(true);
    WiFi.mode(WIFI_AP);

    WiFi.softAP(apName, apPassword);

    Serial.print("IP Hotspot: ");
    Serial.println(WiFi.softAPIP());
  }

  // Halaman pasien
  server.on("/", HTTP_GET, []() {
    server.send_P(
      200,
      "text/html",
      patientPage
    );
  });

  // Halaman perawat
  server.on("/monitor", HTTP_GET, []() {
    server.send_P(
      200,
      "text/html",
      monitorPage
    );
  });

  // Menerima pesan pasien
  server.on("/send", HTTP_GET, handleSend);

  // Mengirim data dashboard
  server.on("/status", HTTP_GET, handleStatus);

  // Mengunduh seluruh riwayat interaksi dalam format CSV untuk dataset AI.
  server.on("/download", HTTP_GET, handleDownloadHistory);

  server.begin();

  Serial.println("Server CareBoard aktif.");
}

// =================================
// 11. LOOP
// =================================

void loop() {
  server.handleClient();
}


/*
  CATATAN PENGGUNAAN CAREBOARD AI:
  1. Ganti GANTI_NAMA_WIFI dan GANTI_PASSWORD_WIFI dengan Wi-Fi yang memiliki internet.
  2. ESP32 mengambil tanggal dan waktu otomatis dari NTP dengan zona WIB (UTC+7).
  3. Setiap klik kebutuhan disimpan ke /careboard_history.csv di flash ESP32.
  4. Unduh data melalui http://ALAMAT-IP-ESP32/download.
  5. Jika waktu belum tersinkronisasi, CSV menandai tanggal/jam sebagai BELUM_TERSINKRON.
     Jangan gunakan baris tersebut sebagai data pelatihan berbasis waktu sebelum diperbaiki.
  6. LittleFS perlu tersedia pada partition scheme ESP32 yang dipilih di Arduino IDE.
*/
