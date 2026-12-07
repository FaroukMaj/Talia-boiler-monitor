// Copy this file to include/secrets.h and enter your own values.
// secrets.h is listed in .gitignore: never commit it.
#pragma once

static const char *mqtt_server = "192.0.2.10";      // your MQTT broker (name or IP address)
static const char *ID_Device = "BOILER001";         // MQTT client ID and access point name
static const char *Client_Num = "mqtt-user";        // MQTT user
static const char *Pass_Cli = "mqtt-password";      // MQTT password
static const char *Topic_Rx = "BOILER001/Rx";       // commands to the device
static const char *Topic_Tx = "BOILER001/Tx";       // state from the device
static const char *AP_Password = "change-me-first"; // Wi-Fi setup / update access point, 8+ characters
