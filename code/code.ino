/*
http://<esp32-ip>/
http://<esp32-ip>/setrtc?date=2026-06-14&time=15:30:00
http://<esp32-ip>/dump
http://<esp32-ip>/status
http://<esp32-ip>/measurement
http://<esp32-ip>/setinterval?seconds=3600
*/

#include <WiFi.h>
#include <Wire.h>
#include <WebServer.h>
#include "RTClib.h"
#include <Adafruit_Sensor.h>
#include <Adafruit_BME280.h>
#include <BH1750.h>
#include "SparkFun_SCD4x_Arduino_Library.h"
#include <stdint.h>

// -------------------- I2C pins for ESP32-C3 --------------------
// Change these to match your wiring.
#define I2C_SDA 8
#define I2C_SCL 9

#define LED_DOWN 7
#define LED_UP 4


/*Put your SSID & Password*/
const char* ssid = "Arpanet_2.4G";  // Enter SSID here
const char* password = "Jindra1974";      //Enter Password here


// -------------------- I2C addresses --------------------
#define AT24C32_ADDR 0x57   // Often 0x57 on DS3231 + AT24C32 modules
                            // Some modules may use 0x50.

// DS3231 address is 0x68, handled by RTClib.

// -------------------- EEPROM layout --------------------
// Important: AT24C32 is usually 32 Kbit = 4096 bytes, not 32 KB.
#define EEPROM_SIZE_BYTES 4096

// Reserve first bytes for metadata/header.
#define EEPROM_MAGIC_ADDR 0
#define EEPROM_INDEX_ADDR 4
#define EEPROM_DATA_START 16

#define EEPROM_MAGIC 0x4D455431UL  // "MET1"

#define RECORD_SIZE 18

#define MAX_RECORDS ((EEPROM_SIZE_BYTES - EEPROM_DATA_START) / RECORD_SIZE)

// AT24C32 page size is typically 32 bytes.
#define EEPROM_PAGE_SIZE 32

// -------------------- RTC --------------------
RTC_DS3231 rtc;

Adafruit_BME280 bmeSensor;
BH1750 lightSensor(0x23); //   0x23 when ADDR pin → GND (default);  0x5C when ADDR pin → VCC
SCD4x scdSensor;

int light_sensor_found;
int scd_sensor_found;
int bme_sensor_found;

// -------------------- SCD41 cache --------------------
bool scd_cache_valid = false;

uint16_t last_scd_co2_ppm = UINT16_MAX;
int16_t last_scd_temperature_x100 = INT16_MAX;
uint8_t last_scd_humidity = UINT8_MAX;

// ------------------------- web server --------------------
WebServer server(80);  

// -------------------- Logging interval --------------------
#define EEPROM_LOG_INTERVAL_ADDR 8

const uint32_t LOG_INTERVAL_MIN_SECONDS = 60UL;
const uint32_t LOG_INTERVAL_MAX_SECONDS = 24UL * 60UL * 60UL;
const uint32_t LOG_INTERVAL_DEFAULT_SECONDS = 60UL;

uint32_t logIntervalSeconds = LOG_INTERVAL_DEFAULT_SECONDS;

// --------------------------------------------------
uint16_t nextRecordIndex = 0;
uint32_t lastLogUnix = 0;
uint32_t lastRtcCheckMillis = 0;

// -------------------- 16-byte record --------------------
// Total: 18 bytes
// timestamp: 4 bytes, Unix time
// bme_temperature_x100: 2 bytes
// scd_temperature_x100: 2 bytes
// bme_humidity: 1 byte
// scd_humidity: 1 byte
// bme_preasure_pa: 2 bytes
// scd_co2_ppm: 2 bytes
// light_lux: 2 bytes  
// crc: 2 bytes, simple checksum
struct __attribute__((packed)) LogRecord {
  uint32_t timestamp;
  int16_t bme_temperature_x100;
  int16_t scd_temperature_x100;
  uint8_t bme_humidity;
  uint8_t scd_humidity;
  uint16_t bme_preasure_pa;
  uint16_t scd_co2_ppm;
  uint16_t light_lux;
  uint16_t crc;
};

// -------------------- EEPROM low-level functions --------------------
void eepromWriteByte(uint16_t memAddr, uint8_t data) {
  Wire.beginTransmission(AT24C32_ADDR);
  Wire.write((uint8_t)(memAddr >> 8));    // high address byte
  Wire.write((uint8_t)(memAddr & 0xFF));  // low address byte
  Wire.write(data);
  Wire.endTransmission();

  delay(5); // EEPROM internal write cycle
}

uint8_t eepromReadByte(uint16_t memAddr) {
  Wire.beginTransmission(AT24C32_ADDR);
  Wire.write((uint8_t)(memAddr >> 8));
  Wire.write((uint8_t)(memAddr & 0xFF));
  Wire.endTransmission();

  Wire.requestFrom(AT24C32_ADDR, 1);
  if (Wire.available()) {
    return Wire.read();
  }

  return 0xFF;
}

void eepromReadBlock(uint16_t memAddr, uint8_t *buffer, uint16_t length) {
  for (uint16_t i = 0; i < length; i++) {
    buffer[i] = eepromReadByte(memAddr + i);
  }
}

// Safe page-aware write.
// This prevents crossing AT24C32 page boundaries during one write operation.
void eepromWriteBlock(uint16_t memAddr, const uint8_t *data, uint16_t length) {
  while (length > 0) {
    uint8_t pageOffset = memAddr % EEPROM_PAGE_SIZE;
    uint8_t spaceInPage = EEPROM_PAGE_SIZE - pageOffset;
    uint8_t chunk = length;

    if (chunk > spaceInPage) {
      chunk = spaceInPage;
    }

    Wire.beginTransmission(AT24C32_ADDR);
    Wire.write((uint8_t)(memAddr >> 8));
    Wire.write((uint8_t)(memAddr & 0xFF));

    for (uint8_t i = 0; i < chunk; i++) {
      Wire.write(data[i]);
    }

    Wire.endTransmission();
    delay(5); // EEPROM write cycle

    memAddr += chunk;
    data += chunk;
    length -= chunk;
  }
}

// -------------------- Store/load uint16/uint32 metadata --------------------

void eepromWriteUint16(uint16_t addr, uint16_t value) {
  uint8_t data[2];
  data[0] = value & 0xFF;
  data[1] = value >> 8;
  eepromWriteBlock(addr, data, 2);
}

uint16_t eepromReadUint16(uint16_t addr) {
  uint8_t data[2];
  eepromReadBlock(addr, data, 2);
  return (uint16_t)data[0] | ((uint16_t)data[1] << 8);
}

void eepromWriteUint32(uint16_t addr, uint32_t value) {
  uint8_t data[4];
  data[0] = value & 0xFF;
  data[1] = (value >> 8) & 0xFF;
  data[2] = (value >> 16) & 0xFF;
  data[3] = (value >> 24) & 0xFF;
  eepromWriteBlock(addr, data, 4);
}

uint32_t eepromReadUint32(uint16_t addr) {
  uint8_t data[4];
  eepromReadBlock(addr, data, 4);

  return ((uint32_t)data[0]) |
         ((uint32_t)data[1] << 8) |
         ((uint32_t)data[2] << 16) |
         ((uint32_t)data[3] << 24);
}

// -------------------- CRC/checksum --------------------

uint16_t simpleChecksum(const uint8_t *data, uint8_t length) {
  uint16_t sum = 0;

  for (uint8_t i = 0; i < length; i++) {
    sum += data[i];
  }

  return sum;
}

// -------------------- EEPROM initialization --------------------
void loadOrInitEepromHeader() {
  uint32_t magic = eepromReadUint32(EEPROM_MAGIC_ADDR);

  if (magic != EEPROM_MAGIC) {
    Serial.println("EEPROM header not found. Initializing...");

    eepromWriteUint32(EEPROM_MAGIC_ADDR, EEPROM_MAGIC);
    eepromWriteUint16(EEPROM_INDEX_ADDR, 0);

    logIntervalSeconds = LOG_INTERVAL_DEFAULT_SECONDS;
    saveLogIntervalToEeprom();

    nextRecordIndex = 0;
  } else {
    nextRecordIndex = eepromReadUint16(EEPROM_INDEX_ADDR);

    if (nextRecordIndex >= MAX_RECORDS) {
      nextRecordIndex = 0;
      eepromWriteUint16(EEPROM_INDEX_ADDR, nextRecordIndex);
    }

    loadLogIntervalFromEeprom();
  }

  Serial.print("Max records: ");
  Serial.println(MAX_RECORDS);

  Serial.print("Log interval: ");
  Serial.print(logIntervalSeconds);
  Serial.println(" seconds");
}

// ------------------- Log Interval helpers ----------------------
bool isValidLogInterval(uint32_t seconds) {
  return seconds >= LOG_INTERVAL_MIN_SECONDS &&
         seconds <= LOG_INTERVAL_MAX_SECONDS;
}

void saveLogIntervalToEeprom() {
  eepromWriteUint32(EEPROM_LOG_INTERVAL_ADDR, logIntervalSeconds);
}

void loadLogIntervalFromEeprom() {
  uint32_t storedInterval = eepromReadUint32(EEPROM_LOG_INTERVAL_ADDR);

  if (isValidLogInterval(storedInterval)) {
    logIntervalSeconds = storedInterval;
  } else {
    logIntervalSeconds = LOG_INTERVAL_DEFAULT_SECONDS;
    saveLogIntervalToEeprom();
  }
}

bool isUnsignedIntegerString(const String &s) {
  if (s.length() == 0) {
    return false;
  }

  for (uint16_t i = 0; i < s.length(); i++) {
    if (!isDigit(s.charAt(i))) {
      return false;
    }
  }

  return true;
}

// -------------- log interval url endpoint handler --------------------
void handle_SetLogInterval() {
  if (!server.hasArg("seconds")) {
    String msg;
    msg += "Missing argument.\n\n";
    msg += "Use:\n";
    msg += "/setinterval?seconds=N\n\n";
    msg += "Allowed range:\n";
    msg += String(LOG_INTERVAL_MIN_SECONDS);
    msg += " .. ";
    msg += String(LOG_INTERVAL_MAX_SECONDS);
    msg += " seconds\n\n";
    msg += "Examples:\n";
    msg += "/setinterval?seconds=60\n";
    msg += "/setinterval?seconds=300\n";
    msg += "/setinterval?seconds=3600\n";

    server.send(400, "text/plain", msg);
    return;
  }

  String secondsStr = server.arg("seconds");

  if (!isUnsignedIntegerString(secondsStr)) {
    server.send(400, "text/plain", "Invalid value. The interval must be an integer number of seconds.\n");
    return;
  }

  uint32_t newInterval = (uint32_t)secondsStr.toInt();

  if (!isValidLogInterval(newInterval)) {
    String msg;
    msg += "Invalid log interval.\n\n";
    msg += "Allowed range is ";
    msg += String(LOG_INTERVAL_MIN_SECONDS);
    msg += " .. ";
    msg += String(LOG_INTERVAL_MAX_SECONDS);
    msg += " seconds.\n";

    server.send(400, "text/plain", msg);
    return;
  }

  logIntervalSeconds = newInterval;
  saveLogIntervalToEeprom();

  // Restart the interval timing from now.
  lastLogUnix = rtc.now().unixtime();

  String msg;
  msg += "Log interval updated successfully.\n";
  msg += "New interval: ";
  msg += String(logIntervalSeconds);
  msg += " seconds\n";
  msg += "Next log will be approximately after this interval.\n";

  Serial.print("Log interval updated to ");
  Serial.print(logIntervalSeconds);
  Serial.println(" seconds");

  server.send(200, "text/plain", msg);
}



// -------------------- Logging --------------------
void eraseAllLogRecords() {
  Serial.println("Erasing all log records from EEPROM...");

  // Erase only the record area. Keep EEPROM_MAGIC and metadata area intact.
  uint8_t erasedBlock[EEPROM_PAGE_SIZE];

  for (uint8_t i = 0; i < EEPROM_PAGE_SIZE; i++) {
    erasedBlock[i] = 0xFF;
  }

  uint16_t addr = EEPROM_DATA_START;
  uint16_t bytesRemaining = EEPROM_SIZE_BYTES - EEPROM_DATA_START;

  while (bytesRemaining > 0) {
    uint8_t chunk = EEPROM_PAGE_SIZE;

    if (chunk > bytesRemaining) {
      chunk = bytesRemaining;
    }

    eepromWriteBlock(addr, erasedBlock, chunk);

    addr += chunk;
    bytesRemaining -= chunk;
  }

  // Reset write index.
  nextRecordIndex = 0;
  eepromWriteUint16(EEPROM_INDEX_ADDR, nextRecordIndex);

  Serial.println("EEPROM log memory erased.");
  Serial.println("Logging index reset to 0.");
}

void writeLogRecord(const LogRecord &record) {
  uint16_t addr = EEPROM_DATA_START + nextRecordIndex * RECORD_SIZE;

  eepromWriteBlock(addr, (const uint8_t *)&record, RECORD_SIZE);

  Serial.print("Wrote record ");
  Serial.print(nextRecordIndex);
  Serial.print(" at EEPROM address ");
  Serial.println(addr);

  nextRecordIndex++;

  if (nextRecordIndex >= MAX_RECORDS) {
    nextRecordIndex = 0;
    Serial.println("EEPROM full. Wrapping to beginning.");
  }

  eepromWriteUint16(EEPROM_INDEX_ADDR, nextRecordIndex);
}

LogRecord takeMeasurement() {
    DateTime now = rtc.now();

  LogRecord record;

  record.timestamp = now.unixtime();

  if( bme_sensor_found ) {
    record.bme_temperature_x100 = (int16_t)(bmeSensor.readTemperature() * 100.0);
    record.bme_humidity = (uint8_t)(bmeSensor.readHumidity());
    record.bme_preasure_pa = (uint16_t)(bmeSensor.readPressure() / 100.0F);
  } else {
    record.bme_temperature_x100 = INT16_MAX;
    record.bme_humidity = UINT8_MAX;
    record.bme_preasure_pa = UINT16_MAX;
  }

  if( light_sensor_found && lightSensor.measurementReady()) {
    record.light_lux = (uint16_t)lightSensor.readLightLevel();
  } else {
    record.light_lux = UINT16_MAX;
  }

  if (scd_sensor_found && scdSensor.readMeasurement()) {
    last_scd_co2_ppm = (uint16_t)(scdSensor.getCO2());
    last_scd_temperature_x100 = (int16_t)(scdSensor.getTemperature() * 100.0);
    last_scd_humidity = (uint8_t)(scdSensor.getHumidity());

    scd_cache_valid = true;
  }

  if (scd_cache_valid) {
    record.scd_co2_ppm = last_scd_co2_ppm;
    record.scd_temperature_x100 = last_scd_temperature_x100;
    record.scd_humidity = last_scd_humidity;
  } else {
    record.scd_co2_ppm = UINT16_MAX;
    record.scd_temperature_x100 = INT16_MAX;
    record.scd_humidity = UINT8_MAX;
  }

  // Calculate checksum over first 14 bytes.
  record.crc = 0;
  record.crc = simpleChecksum((const uint8_t *)&record, RECORD_SIZE - 2);

  return record;
}


void takeMeasurementAndStore() {
  LogRecord record = takeMeasurement();
  writeLogRecord(record);
  Serial.println(recordToString(record));
}


// ---------------- Setting RTC --------------------------------

bool parseDateTimeArgs(DateTime &dt) {
  if (!server.hasArg("date") || !server.hasArg("time")) {
    return false;
  }

  String dateStr = server.arg("date");  // expected: YYYY-MM-DD
  String timeStr = server.arg("time");  // expected: HH:MM:SS

  if (dateStr.length() != 10 || timeStr.length() != 8) {
    return false;
  }

  if (dateStr.charAt(4) != '-' || dateStr.charAt(7) != '-' ||
      timeStr.charAt(2) != ':' || timeStr.charAt(5) != ':') {
    return false;
  }

  int year   = dateStr.substring(0, 4).toInt();
  int month  = dateStr.substring(5, 7).toInt();
  int day    = dateStr.substring(8, 10).toInt();

  int hour   = timeStr.substring(0, 2).toInt();
  int minute = timeStr.substring(3, 5).toInt();
  int second = timeStr.substring(6, 8).toInt();

  if (year < 2020 || year > 2099) return false;
  if (month < 1 || month > 12) return false;
  if (day < 1 || day > 31) return false;
  if (hour < 0 || hour > 23) return false;
  if (minute < 0 || minute > 59) return false;
  if (second < 0 || second > 59) return false;

  dt = DateTime(year, month, day, hour, minute, second);

  // RTClib can validate real calendar dates such as leap years, month lengths, etc.
  if (!dt.isValid()) {
    return false;
  }

  return true;
}

void handle_SetRtc() {
  DateTime newTime;

  if (!parseDateTimeArgs(newTime)) {
    String msg;
    msg += "Invalid or missing date/time arguments.\n\n";
    msg += "Use:\n";
    msg += "/setrtc?date=YYYY-MM-DD&time=HH:MM:SS\n\n";
    msg += "Example:\n";
    msg += "/setrtc?date=2026-06-14&time=15:30:00\n";

    server.send(400, "text/plain", msg);
    return;
  }

  rtc.adjust(newTime);

  // Prevent logging logic from thinking a large time jump occurred.
  lastLogUnix = newTime.unixtime();

  String msg;
  msg += "RTC was set successfully.\n";
  msg += "New RTC time: ";
  msg += newTime.year();
  msg += "-";

  if (newTime.month() < 10) msg += "0";
  msg += newTime.month();
  msg += "-";

  if (newTime.day() < 10) msg += "0";
  msg += newTime.day();
  msg += " ";

  if (newTime.hour() < 10) msg += "0";
  msg += newTime.hour();
  msg += ":";

  if (newTime.minute() < 10) msg += "0";
  msg += newTime.minute();
  msg += ":";

  if (newTime.second() < 10) msg += "0";
  msg += newTime.second();

  msg += "\n";

  Serial.println(msg);

  server.send(200, "text/plain", msg);
}

// -------------------- Optional: read one record back --------------------

bool readLogRecord(uint16_t index, LogRecord &record) {
  if (index >= MAX_RECORDS) {
    return false;
  }

  uint16_t addr = EEPROM_DATA_START + index * RECORD_SIZE;
  eepromReadBlock(addr, (uint8_t *)&record, RECORD_SIZE);

  uint16_t storedCrc = record.crc;
  record.crc = 0;
  uint16_t calculatedCrc = simpleChecksum((const uint8_t *)&record, RECORD_SIZE - 2);
  record.crc = storedCrc;

  return storedCrc == calculatedCrc;
}

String recordToString(const LogRecord &record) {
  DateTime dt(record.timestamp);

  String ptr = "";
  ptr += dt.year();
  ptr += "-";
  if (dt.month() < 10) ptr += "0";
  ptr += dt.month();
  ptr += "-";
  if (dt.day() < 10) ptr += "0";
  ptr += dt.day();
  ptr += " ";
  if (dt.hour() < 10) ptr += "0";
  ptr += dt.hour();
  ptr += ":";
  if (dt.minute() < 10) ptr += "0";
  ptr += dt.minute();
  ptr += ":";
  if (dt.second() < 10) ptr += "0";
  ptr += dt.second();

  ptr += ", bme_temp=";
  ptr += record.bme_temperature_x100 / 100.0;
  ptr += " C";
  ptr += ", bme_humid=";
  ptr += record.bme_humidity;
  ptr += ", bme_preas=";
  ptr += record.bme_preasure_pa;
  ptr += " Pa";
  ptr += ", scd_temp=";
  ptr += record.scd_temperature_x100 / 100.0;
  ptr += " C";
  ptr += ", scd_humid=";
  ptr += record.scd_humidity;
  ptr += ", scd_CO2=";
  ptr += record.scd_co2_ppm;
  ptr += " ppm";
  ptr += ", light=";
  ptr += record.light_lux;
  ptr += " lux";

  return ptr;
}

String recordToCsvRow(const LogRecord &record) {
  DateTime dt(record.timestamp);

  String ptr =  "";

  ptr += dt.year();
  ptr += "-";
  if (dt.month() < 10) ptr += "0";
  ptr += dt.month();
  ptr += "-";
  if (dt.day() < 10) ptr += "0";
  ptr += dt.day();
  ptr += " ";
  if (dt.hour() < 10) ptr += "0";
  ptr += dt.hour();
  ptr += ":";
  if (dt.minute() < 10) ptr += "0";
  ptr += dt.minute();
  ptr += ":";
  if (dt.second() < 10) ptr += "0";
  ptr += dt.second();

  ptr += ",";
  ptr += record.bme_temperature_x100 / 100.0;
  ptr += ",";
  ptr += record.bme_humidity;
  ptr += ",";
  ptr += record.bme_preasure_pa;
  ptr += ",";
  ptr += record.scd_temperature_x100 / 100.0;
  ptr += ",";
  ptr += record.scd_humidity;
  ptr += ",";
  ptr += record.scd_co2_ppm;
  ptr += ",";
  ptr += record.light_lux;

  return ptr;
}

void dumpAllStoredRecordsToSerial() {
  Serial.println();
  Serial.println("Dumping stored EEPROM records...");

  uint16_t recordsToRead = nextRecordIndex;

  for (uint16_t i = 0; i < recordsToRead; i++) {
    LogRecord record;

    bool valid = readLogRecord(i, record);

    if (valid) {
      Serial.print(i);
      Serial.print(", ");
      Serial.println(recordToString(record));
    } else {
      Serial.print(i);
      Serial.println(", invalid CRC or empty record");
    }
  }

  Serial.println("Finished dumping records.");
  Serial.println();
}

void resetLoggingToBeginning() {
  nextRecordIndex = 0;
  eepromWriteUint16(EEPROM_INDEX_ADDR, nextRecordIndex);

  Serial.println("Logging index reset to 0.");
  Serial.println("New records will overwrite old records from the beginning.");
}


// ---- Status page ---------------------------------------
String formatDateTime(const DateTime &dt) {
  char buffer[24];

  snprintf(
    buffer,
    sizeof(buffer),
    "%04d-%02d-%02d %02d:%02d:%02d",
    dt.year(),
    dt.month(),
    dt.day(),
    dt.hour(),
    dt.minute(),
    dt.second()
  );

  return String(buffer);
}

void handle_Status() {
  DateTime now = rtc.now();

  String ptr;

  ptr += "<!DOCTYPE html><html>\n";
  ptr += "<head>\n";
  ptr += "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1.0\">\n";
  ptr += "<meta http-equiv=\"refresh\" content=\"10\">\n";
  ptr += "<title>Meteo Station Status</title>\n";
  ptr += "<style>\n";

  ptr += "body { font-family: Helvetica, Arial, sans-serif; margin: 12px; color: #333; }\n";
  ptr += ".page { max-width: 760px; margin: 0 auto; }\n";
  ptr += "h1 { color: #444; font-size: 24px; }\n";
  ptr += "h2 { margin-top: 22px; color: #444; font-size: 20px; }\n";
  ptr += "table { border-collapse: collapse; width: 100%; max-width: 100%; margin-bottom: 18px; table-layout: fixed; }\n";
  ptr += "td, th { border: 1px solid #ccc; padding: 6px 8px; text-align: left; font-size: 14px; word-wrap: break-word; overflow-wrap: break-word; }\n";
  ptr += "th { background: #eee; }\n";
  ptr += ".ok { color: green; font-weight: bold; }\n";
  ptr += ".bad { color: red; font-weight: bold; }\n";
  ptr += ".note { color: #666; font-size: 13px; }\n";
  
  ptr += "</style>\n";
  ptr += "</head>\n";
  ptr += "<body>\n";
  ptr += "<div class=\"page\">\n";

  ptr += "<h1>Meteo Station Status</h1>\n";

  ptr += "<h2>RTC</h2>\n";
  ptr += "<table>\n";
  ptr += "<tr><th>Setting</th><th>Value</th></tr>\n";
  ptr += "<tr><td>Current RTC time</td><td>";
  ptr += formatDateTime(now);
  ptr += "</td></tr>\n";
  ptr += "<tr><td>Unix timestamp</td><td>";
  ptr += now.unixtime();
  ptr += "</td></tr>\n";
  ptr += "</table>\n";

  ptr += "<h2>Logging memory</h2>\n";
  ptr += "<table>\n";
  ptr += "<tr><th>Setting</th><th>Value</th></tr>\n";

  ptr += "<tr><td>Maximum number of records</td><td>";
  ptr += MAX_RECORDS;
  ptr += "</td></tr>\n";

  ptr += "<tr><td>Next record index</td><td>";
  ptr += nextRecordIndex;
  ptr += "</td></tr>\n";

  ptr += "<tr><td>Used records according to index</td><td>";
  ptr += nextRecordIndex;
  ptr += "</td></tr>\n";

  ptr += "<tr><td>Record size</td><td>";
  ptr += RECORD_SIZE;
  ptr += " bytes</td></tr>\n";

  ptr += "<tr><td>EEPROM size</td><td>";
  ptr += EEPROM_SIZE_BYTES;
  ptr += " bytes</td></tr>\n";

  ptr += "<tr><td>EEPROM data start address</td><td>";
  ptr += EEPROM_DATA_START;
  ptr += "</td></tr>\n";

  ptr += "<tr><td>EEPROM page size</td><td>";
  ptr += EEPROM_PAGE_SIZE;
  ptr += " bytes</td></tr>\n";

  ptr += "<tr><td>AT24C32 I2C address</td><td>0x";
  ptr += String(AT24C32_ADDR, HEX);
  ptr += "</td></tr>\n";

  ptr += "<tr><td>Logging interval</td><td>";
  ptr += logIntervalSeconds;
  ptr += " seconds</td></tr>\n";

  ptr += "<tr><td>Last log Unix time</td><td>";
  ptr += lastLogUnix;
  ptr += "</td></tr>\n";

  ptr += "</table>\n";

  ptr += "<h2>Sensors</h2>\n";
  ptr += "<table>\n";
  ptr += "<tr><th>Sensor</th><th>Status</th></tr>\n";

  ptr += "<tr><td>DS3231 RTC</td><td><span class=\"ok\">OK</span></td></tr>\n";

  ptr += "<tr><td>BME280</td><td>";
  ptr += bme_sensor_found ? "<span class=\"ok\">FOUND</span>" : "<span class=\"bad\">NOT FOUND</span>";
  ptr += "</td></tr>\n";

  ptr += "<tr><td>SCD41</td><td>";
  ptr += scd_sensor_found ? "<span class=\"ok\">FOUND</span>" : "<span class=\"bad\">NOT FOUND</span>";
  ptr += "</td></tr>\n";

  ptr += "<tr><td>BH1750</td><td>";
  ptr += light_sensor_found ? "<span class=\"ok\">FOUND</span>" : "<span class=\"bad\">NOT FOUND</span>";
  ptr += "</td></tr>\n";

  ptr += "</table>\n";

  ptr += "<h2>ESP32 / Wi-Fi</h2>\n";
  ptr += "<table>\n";
  ptr += "<tr><th>Setting</th><th>Value</th></tr>\n";

  ptr += "<tr><td>I2C SDA pin</td><td>";
  ptr += I2C_SDA;
  ptr += "</td></tr>\n";

  ptr += "<tr><td>I2C SCL pin</td><td>";
  ptr += I2C_SCL;
  ptr += "</td></tr>\n";

  ptr += "<tr><td>Wi-Fi SSID</td><td>";
  ptr += ssid;
  ptr += "</td></tr>\n";

  ptr += "<tr><td>IP address</td><td>";
  ptr += WiFi.localIP().toString();
  ptr += "</td></tr>\n";

  ptr += "<tr><td>MAC address</td><td>";
  ptr += WiFi.macAddress();
  ptr += "</td></tr>\n";

  ptr += "<tr><td>RSSI</td><td>";
  ptr += WiFi.RSSI();
  ptr += " dBm</td></tr>\n";

  ptr += "<tr><td>Uptime</td><td>";
  ptr += millis() / 1000;
  ptr += " seconds</td></tr>\n";

  ptr += "</table>\n";

  ptr += "<p><a href=\"/\">Current measurement</a> | ";
  ptr += "<a href=\"/dump\">Dump records</a></p>\n";

  ptr += "</div>\n";
  ptr += "</body></html>\n";

  server.send(200, "text/html", ptr);
}


// ---- WEB server ------------------------------
void handle_NotFound(){
  server.send(404, "text/plain", "Not found");
}


String SendHTML(const LogRecord &record) {
  DateTime measurementTime(record.timestamp);

  String ptr;

  ptr += "<!DOCTYPE html><html>\n";
  ptr += "<head>\n";
  ptr += "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1.0, user-scalable=no\">\n";
  ptr += "<meta http-equiv=\"refresh\" content=\"30\">\n";
  ptr += "<title>Meteo Station</title>\n";
  ptr += "<style>\n";

  ptr += "body { font-family: Helvetica, Arial, sans-serif; margin: 12px; color: #333; }\n";
  ptr += ".page { max-width: 760px; margin: 0 auto; }\n";
  ptr += "h1 { color: #444; font-size: 24px; }\n";
  ptr += "h2 { margin-top: 22px; color: #444; font-size: 20px; }\n";
  ptr += "table { border-collapse: collapse; width: 100%; max-width: 100%; margin-bottom: 18px; table-layout: fixed; }\n";
  ptr += "td, th { border: 1px solid #ccc; padding: 6px 8px; text-align: left; font-size: 14px; word-wrap: break-word; overflow-wrap: break-word; }\n";
  ptr += "th { background: #eee; }\n";
  ptr += ".bad { color: red; font-weight: bold; }\n";
  ptr += ".ok { color: green; font-weight: bold; }\n";
  ptr += ".note { color: #666; font-size: 13px; }\n";
    
  ptr += "</style>\n";
  ptr += "</head>\n";
  ptr += "<body>\n";
  ptr += "<div class=\"page\">\n";
  ptr += "<h1>Meteo Station</h1>\n";

  ptr += "<h2>Measurement time</h2>\n";
  ptr += "<table>\n";
  ptr += "<tr><th>Item</th><th>Value</th></tr>\n";
  ptr += "<tr><td>Time</td><td>";
  ptr += formatDateTime(measurementTime);
  ptr += "</td></tr>\n";
  ptr += "<tr><td>Unix timestamp</td><td>";
  ptr += record.timestamp;
  ptr += "</td></tr>\n";
  ptr += "</table>\n";

  ptr += "<h2>BME280</h2>\n";
  ptr += "<table>\n";
  ptr += "<tr><th>Quantity</th><th>Value</th><th>Unit</th></tr>\n";

  ptr += "<tr><td>Temperature</td><td>";
  if (record.bme_temperature_x100 == INT16_MAX) {
    ptr += "<span class=\"bad\">not available</span>";
  } else {
    ptr += record.bme_temperature_x100 / 100.0;
  }
  ptr += "</td><td>&deg;C</td></tr>\n";

  ptr += "<tr><td>Humidity</td><td>";
  if (record.bme_humidity == UINT8_MAX) {
    ptr += "<span class=\"bad\">not available</span>";
  } else {
    ptr += record.bme_humidity;
  }
  ptr += "</td><td>%</td></tr>\n";

  ptr += "<tr><td>Pressure</td><td>";
  if (record.bme_preasure_pa == UINT16_MAX) {
    ptr += "<span class=\"bad\">not available</span>";
  } else {
    ptr += record.bme_preasure_pa;
  }
  ptr += "</td><td>hPa</td></tr>\n";

  ptr += "</table>\n";

  ptr += "<h2>SCD41</h2>\n";
  ptr += "<table>\n";
  ptr += "<tr><th>Quantity</th><th>Value</th><th>Unit</th></tr>\n";

  ptr += "<tr><td>Temperature</td><td>";
  if (record.scd_temperature_x100 == INT16_MAX) {
    ptr += "<span class=\"bad\">not available</span>";
  } else {
    ptr += record.scd_temperature_x100 / 100.0;
  }
  ptr += "</td><td>&deg;C</td></tr>\n";

  ptr += "<tr><td>Humidity</td><td>";
  if (record.scd_humidity == UINT8_MAX) {
    ptr += "<span class=\"bad\">not available</span>";
  } else {
    ptr += record.scd_humidity;
  }
  ptr += "</td><td>%</td></tr>\n";

  ptr += "<tr><td>CO2</td><td>";
  if (record.scd_co2_ppm == UINT16_MAX) {
    ptr += "<span class=\"bad\">not available</span>";
  } else {
    ptr += record.scd_co2_ppm;
  }
  ptr += "</td><td>ppm</td></tr>\n";

  ptr += "</table>\n";

  ptr += "<h2>BH1750</h2>\n";
  ptr += "<table>\n";
  ptr += "<tr><th>Quantity</th><th>Value</th><th>Unit</th></tr>\n";

  ptr += "<tr><td>Light</td><td>";
  if (record.light_lux == UINT16_MAX) {
    ptr += "<span class=\"bad\">not available</span>";
  } else {
    ptr += record.light_lux;
  }
  ptr += "</td><td>lx</td></tr>\n";

  ptr += "</table>\n";

  ptr += "<p class=\"note\">Page refreshes every 30 seconds.</p>\n";
  ptr += "<p><a href=\"/status\">Status</a> | <a href=\"/dump\">Dump records</a></p>\n";

  ptr += "</div>\n";
  ptr += "</body>\n";
  ptr += "</html>\n";

  return ptr;
}

// ---- JSON endpoint for Home Assistant RESTful integration ----
// GET /measurement
// Units: temperature = deg C, humidity = %, pressure = hPa,
//        CO2 = ppm, light = lux.
// The existing LogRecord uses sentinel values for missing data.
// Convert those sentinels to JSON null instead of reporting them as
// real measurements. Temperatures are stored in hundredths of deg C.
void appendMeasurementJsonField(String &json, const char *name,
                                int32_t rawValue, int32_t missingValue,
                                bool valueIsHundredths, bool addComma) {
  json += '"';
  json += name;
  json += "\":";

  if (rawValue == missingValue) {
    json += "null";
  } else if (valueIsHundredths) {
    json += String(rawValue / 100.0f, 2);
  } else {
    json += String(rawValue);
  }

  if (addComma) {
    json += ',';
  }
}

void handle_Measurement() {
  // Read sensors on demand without changing EEPROM log timing.
  // SCD41 values use the existing cache if a fresh reading is not ready.
  LogRecord record = takeMeasurement();

  String json;
  json.reserve(256);
  json += '{';
  appendMeasurementJsonField(json, "temperature_1", record.bme_temperature_x100, INT16_MAX, true, true);
  appendMeasurementJsonField(json, "temperature_2", record.scd_temperature_x100, INT16_MAX, true, true);
  appendMeasurementJsonField(json, "humidity_1", record.bme_humidity, UINT8_MAX, false, true);
  appendMeasurementJsonField(json, "humidity_2", record.scd_humidity, UINT8_MAX, false, true);
  appendMeasurementJsonField(json, "pressure", record.bme_preasure_pa, UINT16_MAX, false, true);
  appendMeasurementJsonField(json, "co2", record.scd_co2_ppm, UINT16_MAX, false, true);
  appendMeasurementJsonField(json, "light", record.light_lux, UINT16_MAX, false, false);
  json += '}';

  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", json);
}

void handle_OnConnect() {

  LogRecord record = takeMeasurement();

  server.send(200, "text/html", SendHTML(record)); 
}

void handle_Dump() {

  String ptr =  "index,time,bme_temp[C],bme_humidity,bme_preasure[Pa],scd_temp[C],scd_humidity,scd_co2[ppm],light[lux]\n";
  uint16_t recordsToRead = nextRecordIndex;

  for (uint16_t i = 0; i < MAX_RECORDS; i++) {
    LogRecord record;

    bool valid = readLogRecord(i, record);

    if (valid) {

      ptr += i;
      ptr += ", ";
      ptr += recordToCsvRow(record);
      ptr += "\n";
    } 
  }

  server.send(200, "text/plain", ptr ); 
}


// ---- setup WEB server ------------------------------
void setupWebServer(void) {
  // Connect to wifi
  Serial.println("Connecting to ");
  Serial.println(ssid);

  // Wi-Fi connect
  WiFi.mode(WIFI_STA);
  Serial.println("Mac address:");
  Serial.println(WiFi.macAddress());
  //connect to your local wi-fi network
  WiFi.begin(ssid, password);

  //check wi-fi is connected to wi-fi network
  while (WiFi.status() != WL_CONNECTED) {
    delay(1000);
    Serial.print(".");
  }

  Serial.println("");
  Serial.println("WiFi connected..!");
  Serial.print("Got IP: ");  
  Serial.println(WiFi.localIP());

  server.on("/", handle_OnConnect);
  server.onNotFound(handle_NotFound);
  server.on("/dump", handle_Dump);
  server.on("/setrtc", handle_SetRtc);
  server.on("/status", handle_Status);
  server.on("/measurement", HTTP_GET, handle_Measurement);
  server.on("/setinterval", handle_SetLogInterval);

  server.begin();
  Serial.println("HTTP server started");
}


// -------------------- Setup --------------------
void setup() {

  // switch off LEDs
  pinMode(LED_DOWN, OUTPUT);
  pinMode(LED_UP, OUTPUT);
  digitalWrite(LED_DOWN, LOW);
  digitalWrite(LED_UP, LOW);

  //
  Serial.begin(115200);
  delay(1000);

  Wire.begin(I2C_SDA, I2C_SCL);

  Serial.println("ESP32-C3 Meteo Logger starting...");

  // DS3231 RTC init
  if (!rtc.begin()) {
    Serial.println("ERROR: Could not find DS3231 RTC.");
    while (1) {
      delay(1000);
    }
  }

  if (rtc.lostPower()) {
    Serial.println("RTC lost power. Setting time to compile time.");
    rtc.adjust(DateTime(F(__DATE__), F(__TIME__)));

    // You can also set time manually:
    // rtc.adjust(DateTime(2026, 6, 7, 12, 0, 0));
  }

  // BME280 sensor init
  bme_sensor_found = bmeSensor.begin(0x76);
  if( !bme_sensor_found ) 
  {
    Serial.println("ERROR: Could not find BME280 sensor.");    
  }

  // SCD41 sensor init
  scd_sensor_found = scdSensor.begin();
  if (!scd_sensor_found) {
    Serial.println("ERROR: Could not find SCD41 sensor.");
  } else {
    scdSensor.startPeriodicMeasurement();
  }

  //
  light_sensor_found = lightSensor.begin(BH1750::CONTINUOUS_HIGH_RES_MODE);
  if( !light_sensor_found) 
  {
    Serial.println("ERROR: Could not find BH1750 sensor.");
  } 

  // enforce erasure
  //eepromWriteUint16(EEPROM_INDEX_ADDR, 0);
  loadOrInitEepromHeader();

  // First read all already stored records.
  //dumpAllStoredRecordsToSerial();

  // Then start logging again from the beginning.
  //resetLoggingToBeginning();

  DateTime now = rtc.now();
  lastLogUnix = now.unixtime();

  // Take first measurement immediately after boot.
  Serial.println("Waiting 5s before first measurement...");    
  delay(5000);
  takeMeasurementAndStore();
  lastLogUnix = rtc.now().unixtime();

  // start web server
  setupWebServer();
}

// -------------------- Main loop --------------------

void checkRtcAndLog() {
  DateTime now = rtc.now();
  uint32_t currentUnix = now.unixtime();

  if (currentUnix - lastLogUnix >= logIntervalSeconds) {
  takeMeasurementAndStore();

  // Keep the interval regular.
  lastLogUnix += logIntervalSeconds;

  // If ESP32 was stopped or delayed for too long, resync.
  if (currentUnix - lastLogUnix > logIntervalSeconds) {
    lastLogUnix = currentUnix;
  }
}

}

void loop() {
  server.handleClient();
  
  if (millis() - lastRtcCheckMillis >= 1000) {
    lastRtcCheckMillis = millis();
    checkRtcAndLog();
  }
}

