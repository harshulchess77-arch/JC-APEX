
#include <heltec_unofficial.h>

void setup() {
  heltec_setup();

  Serial.println("GPS + Voltage LoRa Receiver");
  Serial.println("Starting LoRa...");

  // Must match transmitter settings
  int state = radio.begin(905.2, 250.0, 9, 7, 0x12, 0);

  if (state != RADIOLIB_ERR_NONE) {
    Serial.print("LoRa initialization failed: ");
    Serial.println(state);

    while (true) {
      delay(1000);
    }
  }

  Serial.println("LoRa ready!");
  Serial.println("Waiting for packets...");
}

void loop() {
  String packet;

  int state = radio.receive(packet);

  if (state == RADIOLIB_ERR_NONE) {

    // FIX(fallback): reject implausibly long/short packets before parsing.
    // A valid DATA payload is well under 80 bytes.
    if (packet.length() < 10 || packet.length() > 96) {
      Serial.println("Rejected packet (bad length)");
      return;
    }

    int gpsValid;
    double latitude;
    double longitude;
    int satellites;
    double speedMph;
    double actualVoltage;

    int result = sscanf(
      packet.c_str(),
      "%d,%lf,%lf,%d,%lf,%lf",
      &gpsValid,
      &latitude,
      &longitude,
      &satellites,
      &speedMph,
      &actualVoltage
    );

    if (result == 6) {

      Serial.println();
      Serial.println("========== RECEIVED DATA ==========");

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

      // Machine-readable line for Python dashboard
      Serial.printf(
        "DATA,%d,%.6f,%.6f,%d,%.2f,%.3f\n",
        gpsValid,
        latitude,
        longitude,
        satellites,
        speedMph,
        actualVoltage
      );

      Serial.println("==================================");

    } else {
      Serial.println("Invalid packet!");
      Serial.println(packet);
    }

  } else if (state != RADIOLIB_ERR_RX_TIMEOUT) {
    Serial.print("Receive error: ");
    Serial.println(state);
  }
}
