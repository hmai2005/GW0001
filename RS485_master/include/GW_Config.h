#pragma once

// Ethernet pins and MAC match GW001. Keep these IPs for the supplied app.
#define GW_BOARD_IP   192,168,10,20
#define GW_LAPTOP_IP  192,168,10,10
#define GW_NETMASK    255,255,255,0
#define GW_APP_PORT   5000

// Wi-Fi is normally OFF. Only used on request or for a local OTA transfer.
// Set the 2.4 GHz network and laptop Wi-Fi IPv4. No credentials in the ZIP.
#define WIFI_SSID      ""
#define WIFI_PASSWORD  ""
#define WIFI_SERVER_IP "192.168.40.100"
#define GW_OTA_PORT    8000

// Gateway Studio checks this exact wire version in the extended STATUS.
#define FIRMWARE_VERSION "1.2.0-LAN"
#define GW_BUILD_ID "GW001-Station-r6-OTA-TEST01"
#define POLL_PERIOD 200UL
#define SEND_PERIOD 100UL
#define ACK_TIMEOUT 1500UL
#define RTC_SET_ON_BOOT false
#define RTC_SET_IF_INVALID true

#define AI_LOG_PERIOD_MS 1000UL
#define GW_SD_HZ 10000000UL
