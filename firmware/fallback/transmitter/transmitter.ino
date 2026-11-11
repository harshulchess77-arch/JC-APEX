
#include <heltec_unofficial.h>
#include <TinyGPSPlus.h>

// GPS setup
HardwareSerial GPSSerial(1);
TinyGPSPlus gps;

// Transmission timing
const unsigned long SEND_INTERVAL = 1500;
unsigned long lastSend = 0;

// Voltage sensor setup
const int VOLTAGE_PIN = 19;

const float R_TOP = 820000.0;
const float R_BOTTOM = 47000.0;

const int NUM_SAMPLES = 20;

void setup() {
  heltec_setup();

  // GPS: TX -> GPIO20, RX -> GPIO26
  // FIX(fallback): enlarge UART1 RX ring buffer BEFORE begin() so the 115200
  // baud NMEA stream is not lost while the loop blocks on sampling/transmit.
  GPSSerial.setRxBufferSize(2048);
  GPSSerial.begin(115200, SERIAL_8N1, 20, 26);

  // ADC setup
  analogReadResolution(12);
  analogSetPinAttenuation(VOLTAGE_PIN, ADC_11db);

  Serial.println("GPS + Voltage LoRa Transmitter");

  // LoRa settings
  int state = radio.begin(905.2, 250.0, 9, 7, 0x12, 0);

  if (state != RADIOLIB_ERR_NONE) {
    Serial.print("LoRa initialization failed: ");
    Serial.println(state);

    while (true) {
      delay(1000);
    }
  }

  Serial.println("LoRa ready!");
}

void loop() {

  // Read incoming GPS data
  while (GPSSerial.available()) {
    gps.encode(GPSSerial.read());
  }

  // Send every 1.5 seconds
  if (millis() - lastSend >= SEND_INTERVAL) {
    lastSend = millis();

    // Read voltage sensor
    unsigned long totalMilliVolts = 0;

    for (int i = 0; i < NUM_SAMPLES; i++) {
      totalMilliVolts += analogReadMilliVolts(VOLTAGE_PIN);
      delay(5);
    }

    float pinVoltage =
      (totalMilliVolts / (float)NUM_SAMPLES) / 1000.0;

    float actualVoltage =
      pinVoltage * (R_TOP + R_BOTTOM) / R_BOTTOM;

    // Voltage calibration correction
    actualVoltage = (actualVoltage * 1.083333) - 0.425;

    // Default values if GPS isn't valid
    double latitude = 0.0;
    double longitude = 0.0;
    int satellites = 0;
    double speedMph = 0.0;

    // FIX(fallback): isValid() stays true after a fix is lost; also require
    // the location to have been updated within the last 2 seconds.
    bool gpsValid = gps.location.isValid() && gps.location.age() < 2000;

    if (gpsValid) {
      latitude = gps.location.lat();
      longitude = gps.location.lng();
    }

    if (gps.satellites.isValid()) {
      satellites = gps.satellites.value();
    }

    if (gps.speed.isValid()) {
      speedMph = gps.speed.mph();
    }

    // Packet format:
    // gpsValid,latitude,longitude,satellites,speed,voltage
    String packet =
      String(gpsValid ? 1 : 0) + "," +
      String(latitude, 6) + "," +
      String(longitude, 6) + "," +
      String(satellites) + "," +
      String(speedMph, 2) + "," +
      String(actualVoltage, 3);

    Serial.println();
    Serial.println("========== TRANSMITTING ==========");

    Serial.print("GPS Valid: ");
    Serial.println(gpsValid ? "YES" : "NO");

    Serial.print("Latitude: ");
    Serial.println(latitude, 6);

    Serial.print("Longitude: ");
    Serial.println(longitude, 6);

    Serial.print("Satellites: ");
    Serial.println(satellites);

    Serial.print("Speed: ");
    Serial.print(speedMph, 2);
    Serial.println(" mph");

    Serial.print("Input Voltage: ");
    Serial.print(actualVoltage, 3);
    Serial.println(" V");

    Serial.print("Packet: ");
    Serial.println(packet);

    int state = radio.transmit(packet);

    if (state == RADIOLIB_ERR_NONE) {
      Serial.println("Packet sent successfully!");
    } else {
      Serial.print("Transmission failed: ");
      Serial.println(state);
    }

    Serial.println("==================================");
  }
}
