"""Test natif ASan/UBSan du module ZigbeeUart (multi-sondes, zones, expiration, MQTT/discovery, commandes, GPIO)."""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
ARDUINO_JSON_SRC = ROOT / ".pio/libdeps/heltec_wifi_lora_32_V3/ArduinoJson/src"

test_cpp = r'''
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <map>
#include <functional>

using byte = unsigned char;

class String : public std::string {
public:
    using std::string::string;
    String() = default;
    String(const std::string& s) : std::string(s) {}
    explicit String(unsigned int v) : std::string(std::to_string(v)) {}
    explicit String(int v) : std::string(std::to_string(v)) {}
    explicit String(unsigned long v) : std::string(std::to_string(v)) {}
    bool isEmpty() const { return empty(); }
};

uint32_t g_nowMs = 1000;
uint32_t millis() { return g_nowMs; }

void debug(const char*, ...) {}
void info(const char*, ...) {}
void error(const char*, ...) {}
unsigned g_warnings = 0;
void warning(const String&) { ++g_warnings; }

#define BOARD_HELTEC 1
#define DS18B20_PIN 33
#define SERIAL_8N1 0x800001c

struct FakeHardwareSerial {
    bool running = false;
    int8_t rx = -1, tx = -1;
    uint32_t baud = 0;
    size_t rxBufSize = 256;
    int writeSpace = 128;
    std::string rxQueue;
    std::vector<std::string> txFrames;

    void setRxBufferSize(size_t s) { rxBufSize = s; }
    void begin(uint32_t b, uint32_t, int8_t r, int8_t t) {
        running = true; baud = b; rx = r; tx = t;
    }
    void end() { running = false; }
    int available() const { return static_cast<int>(rxQueue.size()); }
    int read() {
        if (rxQueue.empty()) return -1;
        unsigned char c = static_cast<unsigned char>(rxQueue.front());
        rxQueue.erase(rxQueue.begin());
        return c;
    }
    int availableForWrite() const { return writeSpace; }
    size_t write(const uint8_t* data, size_t len) {
        txFrames.emplace_back(reinterpret_cast<const char*>(data), len);
        return len;
    }
    void inject(const std::string& s) { rxQueue += s; }
} Serial1;

#include <ArduinoJson.h>

struct MqttTopic {
    String full;
    MqttTopic() = default;
    MqttTopic(const String& s, int = 0, bool = true) : full(s) {}
};
struct MqttEntity {
    String id, name, component;
    MqttTopic stateTopic, commandTopic, availabilityTopic;
    void set(const String&, const String&) {}
};
struct MqttDevice {
    String baseTopic = "frisquet";
};
struct Published { std::string payload; bool retain; unsigned count; };
struct MqttManager {
    MqttDevice dev;
    bool online = true;
    bool lastAvailability = false;
    float lastPublishedTemp = NAN;
    std::map<std::string, std::function<void(const String&)>> handlers;
    std::map<std::string, Published> published;

    MqttDevice* getDevice(const char*) { return &dev; }
    bool connected() const { return online; }
    void registerEntity(MqttDevice&, MqttEntity&, bool) {}
    void removeEntityDiscovery(MqttDevice&, MqttEntity&) {}
    void onCommand(const MqttEntity& e, std::function<void(const String&)> cb) {
        handlers[e.commandTopic.full] = cb;
    }
    void onCommand(const MqttTopic& t, std::function<void(const String&)> cb) {
        handlers[t.full] = cb;
    }
    void publishAvailability(const MqttEntity&, bool avail) { lastAvailability = avail; }
    void publishState(const MqttEntity&, float v, uint8_t) { lastPublishedTemp = v; }
    bool publish(const String& topic, const String& payload, bool retain) {
        if (!online) return false;
        auto& p = published[topic];
        p.payload = payload; p.retain = retain; ++p.count;
        return true;
    }
    static String compose(std::initializer_list<String> parts) {
        String out;
        for (const auto& p : parts) {
            if (!out.empty()) out += "/";
            out += p;
        }
        return out;
    }
    bool has(const std::string& topic) const { return published.count(topic) != 0; }
    const std::string& payload(const std::string& topic) const { return published.at(topic).payload; }
};

struct Config {
    bool _zigbee = true;
    uint8_t _rx = 19, _tx = 20;
    bool _swap = false;
    uint16_t _timeout = 900;
    uint8_t _zones = 0;
    bool _z1 = true, _z2 = true, _z3 = false;
    bool _sondeExt = false, _ds18 = false;
    String _sensor[3] = {"auto", "auto", "auto"};
    String _aliases = "{}";
    unsigned saves = 0;

    bool useZigbee() const { return _zigbee; }
    void useZigbee(bool v) { _zigbee = v; }
    uint8_t zigbeeRxPin() const { return _rx; }
    uint8_t zigbeeTxPin() const { return _tx; }
    bool zigbeeSwapPins() const { return _swap; }
    void zigbeeSwapPins(bool v) { _swap = v; }
    uint8_t zigbeeActualRxPin() const { return _swap ? _tx : _rx; }
    uint8_t zigbeeActualTxPin() const { return _swap ? _rx : _tx; }
    uint16_t zigbeeTimeoutSec() const { return _timeout; }
    bool useZigbeeZone(uint8_t z) const { return (_zones & (1U << (z - 1))) != 0; }
    void useZigbeeZone(uint8_t z, bool en) {
        if (en) _zones |= (1U << (z - 1));
        else _zones &= ~(1U << (z - 1));
    }
    const String& zigbeeZoneSensor(uint8_t z) const { return _sensor[z - 1]; }
    void zigbeeZoneSensor(uint8_t z, const String& k) { _sensor[z - 1] = k; }
    const String& zigbeeAliases() const { return _aliases; }
    void zigbeeAliases(const String& j) { _aliases = j; }
    bool useZone1() const { return _z1; }
    bool useZone2() const { return _z2; }
    bool useZone3() const { return _z3; }
    bool useSondeExterieure() const { return _sondeExt; }
    bool useDS18B20() const { return _ds18; }
    void save() { ++saves; }
};

struct Zone {
    bool zigbee = false;
    float ambient = NAN;
    unsigned updates = 0, expirations = 0;
    void setSondeZigbee(bool v) { zigbee = v; if (v && updates == 0) ambient = NAN; }
    bool actualiserAmbianteZigbee(float t) {
        if (!zigbee) return false;
        ambient = std::round(t * 10.0f) / 10.0f;
        ++updates;
        return true;
    }
    void expirerAmbianteZigbee() {
        if (!zigbee) return;
        ambient = NAN;
        ++expirations;
    }
};

#include "ZigbeeUart.inc"

static void pump(ZigbeeUart& zb, int loops = 40) {
    for (int i = 0; i < loops; ++i) zb.loop();
}
static bool contains(const std::string& haystack, const char* needle) {
    return haystack.find(needle) != std::string::npos;
}

static const char* A = "00158d0001234567";
static const char* B = "a4c138aabbccdd01";

int main() {
    // 1. Validation des broches GPIO sur Heltec V3
    assert(ZigbeeUart::validPins(19, 20, false));
    assert(ZigbeeUart::validPins(20, 19, false));
    assert(!ZigbeeUart::validPins(19, 19, false));
    for (uint8_t bad : {0, 8, 9, 10, 11, 12, 13, 14, 17, 18, 21, 26, 30, 32, 36, 43, 44, 45, 46, 49}) {
        assert(!ZigbeeUart::validPins(bad, 20, false));
        assert(!ZigbeeUart::validPins(19, bad, false));
    }
    assert(ZigbeeUart::validPins(33, 20, false));
    assert(!ZigbeeUart::validPins(33, 20, true)); // Conflit DS18B20 actif
    assert(ZigbeeUart::validSensorKey("auto") && ZigbeeUart::validSensorKey(A));
    assert(ZigbeeUart::validSensorKey("0xF5CE") && ZigbeeUart::validSensorKey("default"));
    assert(!ZigbeeUart::validSensorKey("00158d000123456") && !ZigbeeUart::validSensorKey("0xF5CEZ"));
    assert(!ZigbeeUart::validSensorKey("../x") && !ZigbeeUart::validSensorKey(nullptr));

    // 2. Initialisation : status + devices au boot, commandes H2 et durée permit_join
    Config cfg;
    cfg.useZigbeeZone(1, true);
    MqttManager mqtt;
    Zone z1, z2, z3;
    ZigbeeUart zb(cfg, mqtt, z1, z2, z3);
    zb.begin();

    assert(zb.isInitialized() && Serial1.running && Serial1.rxBufSize == ZigbeeUart::kRxBufferSize);
    assert(Serial1.rx == 19 && Serial1.tx == 20 && Serial1.baud == 115200);
    assert(z1.zigbee && !z2.zigbee && !z3.zigbee);
    assert(Serial1.txFrames.size() == 2);
    assert(Serial1.txFrames[0] == "{\"cmd\":\"status\"}\n");
    assert(Serial1.txFrames[1] == "{\"cmd\":\"devices\"}\n");

    assert(zb.sendCommand("permit_join"));
    assert(Serial1.txFrames.back() == "{\"cmd\":\"permit_join\"}\n");
    assert(zb.sendCommand("permit_join", 60));
    assert(Serial1.txFrames.back() == "{\"cmd\":\"permit_join\",\"duration\":60}\n");
    assert(zb.sendCommand("permit_join", 0));
    assert(Serial1.txFrames.back() == "{\"cmd\":\"permit_join\",\"duration\":0}\n");
    assert(!zb.sendCommand("permit_join", 255));
    assert(!zb.sendCommand("status", 10));
    assert(zb.sendCommand("factory_reset"));  // autorisé depuis le portail (confirmation côté web)
    assert(Serial1.txFrames.back() == "{\"cmd\":\"factory_reset\"}\n");
    assert(!zb.sendCommand("reboot"));
    assert(!zb.sendCommand(nullptr));

    // 3. Logs de démarrage H2, octets parasites, débordement de ligne et trame mono-sonde historique
    Serial1.inject("ESP-ROM:esp32h2-20221101\r\n");
    Serial1.inject("I (312) ZIGBEE: Coordinator started\n");
    Serial1.inject(std::string(600, 'X') + "\n"); // Débordement > 511 octets
    Serial1.inject(std::string("\xFE\x00", 2) + "{\"temp\":20.54,\"unit\":\"C\"}\n");
    g_nowMs = 5000;
    pump(zb);

    assert(zb.overflowCount() == 1);
    assert(zb.ignoredLines() == 2);
    assert(zb.rxTempCount() == 1);
    assert(zb.hasValidTemperature(5000));
    assert(std::fabs(zb.currentTemperature(5000) - 20.54f) < 0.001f);
    assert(std::fabs(z1.ambient - 20.5f) < 0.001f);   // zone 1 en "auto"
    assert(mqtt.lastAvailability && std::fabs(mqtt.lastPublishedTemp - 20.5f) < 0.001f);
    const ZigbeeDevice* legacy = zb.findDevice("default");
    assert(legacy && !legacy->hasIeee && zb.deviceCount() == 1);
    for (const auto& kv : mqtt.published) assert(!contains(kv.first, "default")); // pas d'entité HA sans IEEE

    // Une ligne de 400 octets (< 512) est désormais acceptée intégralement
    {
        std::string longLine = "{\"status\":\"joined\",\"pad\":\"" + std::string(360, 'p') + "\"}\n";
        Serial1.inject(longLine);
        pump(zb);
        assert(zb.overflowCount() == 1 && contains(zb.lastStatus(), "joined") == true);
    }

    // 4. Bornes réalistes (-30..+60 °C) et types invalides
    Serial1.inject("{\"temp\":-30.0,\"unit\":\"C\"}\n");
    Serial1.inject("{\"temp\":60.0}\n");
    Serial1.inject("{\"temp\":-30.1,\"unit\":\"C\"}\n");
    Serial1.inject("{\"temp\":60.1,\"unit\":\"C\"}\n");
    Serial1.inject("{\"temp\":\"21.0\",\"unit\":\"C\"}\n");
    Serial1.inject("{\"temp\":true}\n");
    Serial1.inject("{\"temp\":70.0,\"unit\":\"F\"}\n");
    g_nowMs = 6000;
    pump(zb);
    assert(zb.rxTempCount() == 3);
    assert(zb.invalidTempCount() == 5);
    assert(std::fabs(zb.currentTemperature(6000) - 60.0f) < 0.001f);

    // 5. Réponse status H2 : capture + topic coordinateur (retain si "role")
    Serial1.inject("{\"status\":\"joined\",\"role\":\"coordinator\",\"pan\":\"0xA818\",\"ch\":15,\"addr\":\"0x0000\",\"permit_join\":0,\"devices\":2}\n");
    g_nowMs = 7000;
    pump(zb);
    assert(contains(zb.lastStatus(), "\"devices\":2"));
    assert(mqtt.has("frisquet/zigbee/coordinator/status"));
    assert(mqtt.published["frisquet/zigbee/coordinator/status"].retain);
    assert(contains(mqtt.payload("frisquet/zigbee/coordinator/status"), "coordinator"));
    Serial1.inject("{\"status\":\"permit_join\",\"duration\":60}\n");
    pump(zb);
    assert(!mqtt.published["frisquet/zigbee/coordinator/status"].retain);
    assert(std::fabs(zb.currentTemperature(7000) - 60.0f) < 0.001f);

    // 6. Multi-sondes par IEEE + trames partielles (hum/batt/press n'écrasent pas temp)
    g_nowMs = 10000;
    Serial1.inject(std::string("{\"ieee\":\"") + A + "\",\"src\":\"0xF5CE\",\"ep\":1,\"temp\":21.6,\"unit\":\"C\"}\n");
    Serial1.inject(std::string("{\"ieee\":\"") + A + "\",\"src\":\"0xF5CE\",\"ep\":1,\"hum\":48.2}\n");
    Serial1.inject(std::string("{\"ieee\":\"") + A + "\",\"src\":\"0xF5CE\",\"ep\":1,\"batt\":92,\"volt\":3000}\n");
    Serial1.inject(std::string("{\"ieee\":\"") + B + "\",\"src\":\"0x1A2B\",\"ep\":1,\"press\":1013}\n");
    Serial1.inject(std::string("{\"ieee\":\"") + B + "\",\"src\":\"0x1A2B\",\"ep\":1,\"temp\":19.04,\"unit\":\"C\"}\n");
    Serial1.inject(std::string("{\"ieee\":\"") + B + "\",\"src\":\"0x1A2B\",\"ep\":1,\"hum\":140}\n"); // invalide
    pump(zb);
    assert(zb.deviceCount() == 3);
    const ZigbeeDevice* da = zb.findDevice(A);
    const ZigbeeDevice* db = zb.findDevice(B);
    assert(da && db && da->hasIeee && db->hasIeee);
    assert(std::fabs(da->temp - 21.6f) < 0.001f && std::fabs(da->hum - 48.2f) < 0.001f);
    assert(da->batt == 92 && da->volt == 3000 && std::isnan(da->press));
    assert(std::strcmp(da->src, "0xF5CE") == 0 && da->ep == 1);
    assert(std::fabs(db->press - 1013.0f) < 0.001f && std::isnan(db->hum));
    assert(zb.invalidTempCount() == 6);
    assert(da->online && db->online);
    // Mode "auto" : dernière température reçue toutes sondes confondues (B)
    assert(std::fabs(z1.ambient - 19.0f) < 0.001f);

    // 7. Affectation d'une sonde précise par zone
    cfg.useZigbeeZone(2, true);
    cfg.zigbeeZoneSensor(2, B);
    cfg.zigbeeZoneSensor(1, A);
    zb.syncZonesConfig();
    assert(z2.zigbee && std::fabs(z2.ambient - 19.0f) < 0.001f);
    assert(std::fabs(z1.ambient - 21.6f) < 0.001f);
    const unsigned z2Updates = z2.updates;
    g_nowMs = 20000;
    Serial1.inject(std::string("{\"ieee\":\"") + A + "\",\"src\":\"0xF5CE\",\"ep\":1,\"temp\":22.04,\"unit\":\"C\"}\n");
    pump(zb);
    assert(std::fabs(z1.ambient - 22.0f) < 0.001f);
    assert(z2.updates == z2Updates && std::fabs(z2.ambient - 19.0f) < 0.001f); // B inchangée
    assert(std::fabs(zb.sensorTemperature(B, g_nowMs) - 19.04f) < 0.001f);
    assert(std::fabs(zb.sensorTemperature("auto", g_nowMs) - 22.04f) < 0.001f);
    assert(std::isnan(zb.sensorTemperature("0123456789abcdef", g_nowMs)));

    // 8. Passerelle MQTT : état consolidé, disponibilité et discovery Home Assistant
    const std::string stA = std::string("frisquet/zigbee/") + A + "/state";
    const std::string avA = std::string("frisquet/zigbee/") + A + "/availability";
    assert(mqtt.has(stA) && mqtt.published[stA].retain);
    assert(contains(mqtt.payload(stA), "\"temp\":22.04") && contains(mqtt.payload(stA), "\"hum\":48.2"));
    assert(contains(mqtt.payload(stA), "\"batt\":92") && contains(mqtt.payload(stA), "\"volt\":3000"));
    assert(contains(mqtt.payload(stA), "\"src\":\"0xF5CE\"") && !contains(mqtt.payload(stA), "press"));
    assert(mqtt.payload(avA) == "online" && mqtt.published[avA].retain);
    const std::string discT = std::string("homeassistant/sensor/ofv_zb_") + A + "_temperature/config";
    for (const char* m : {"temperature", "humidity", "battery", "voltage"}) {
        assert(mqtt.has(std::string("homeassistant/sensor/ofv_zb_") + A + "_" + m + "/config"));
    }
    assert(!mqtt.has(std::string("homeassistant/sensor/ofv_zb_") + A + "_pressure/config"));
    assert(mqtt.has(std::string("homeassistant/sensor/ofv_zb_") + B + "_pressure/config"));
    assert(!mqtt.has(std::string("homeassistant/sensor/ofv_zb_") + B + "_humidity/config")); // valeur invalide
    {
        JsonDocument d;
        assert(!deserializeJson(d, mqtt.payload(discT)));
        assert(mqtt.published[discT].retain);
        assert(std::string(d["unique_id"].as<const char*>()) == std::string("ofv_zb_") + A + "_temperature");
        assert(std::string(d["state_topic"].as<const char*>()) == stA);
        assert(std::string(d["availability_topic"].as<const char*>()) == avA);
        assert(std::string(d["value_template"].as<const char*>()) == "{{ value_json.temp }}");
        assert(std::string(d["device_class"].as<const char*>()) == "temperature");
        assert(std::string(d["device"]["identifiers"][0].as<const char*>()) == std::string("ofv_zb_") + A);
        assert(std::string(d["device"]["via_device"].as<const char*>()) == "openFrisquetVisio");
        JsonDocument batt;
        assert(!deserializeJson(batt, mqtt.payload(std::string("homeassistant/sensor/ofv_zb_") + A + "_battery/config")));
        assert(std::string(batt["entity_category"].as<const char*>()) == "diagnostic");
        assert(mqtt.payload(discT).size() < 1024);
    }
    const unsigned discCount = mqtt.published[discT].count;
    Serial1.inject(std::string("{\"ieee\":\"") + A + "\",\"src\":\"0xF5CE\",\"ep\":1,\"temp\":22.5,\"unit\":\"C\"}\n");
    pump(zb);
    assert(mqtt.published[discT].count == discCount);  // discovery publiée une seule fois par métrique
    assert(contains(mqtt.payload(stA), "\"temp\":22.5"));

    // 9. Réponse {"cmd":"devices"} : modèle/fabricant, puis devices_end
    Serial1.inject(std::string("{\"device\":{\"ieee\":\"") + A + "\",\"src\":\"0xF5CE\",\"ep\":1,\"manuf\":\"eWeLink\",\"model\":\"TH01\",\"clusters\":[\"temp\",\"hum\",\"batt\"],\"ready\":true,\"last_seen\":42,\"temp\":21.6}}\n");
    Serial1.inject("{\"status\":\"devices_end\",\"count\":2}\n");
    pump(zb);
    assert(std::strcmp(da->model, "TH01") == 0 && std::strcmp(da->manuf, "eWeLink") == 0 && da->ready);
    assert(zb.lastDevicesCount() == 2);
    assert(contains(zb.lastStatus(), "permit_join"));  // devices_end n'écrase pas le dernier status
    assert(mqtt.published[discT].count == discCount + 1);  // republication (modèle connu)
    assert(contains(mqtt.payload(discT), "\"model\":\"TH01\"") && contains(mqtt.payload(stA), "\"model\":\"TH01\""));

    // 10. Alias persistant (NVS) + republication du nom du device HA
    assert(zb.setAlias(A, "Salon"));
    assert(cfg.saves == 1 && contains(cfg.zigbeeAliases(), "Salon"));
    pump(zb);
    assert(std::strcmp(da->displayName(), "Salon") == 0);
    assert(contains(mqtt.payload(discT), "\"name\":\"Salon\"") && contains(mqtt.payload(stA), "\"name\":\"Salon\""));
    assert(!zb.setAlias(A, "0123456789012345678901234567890123")); // > 32 caractères
    assert(!zb.setAlias("auto", "x") && !zb.setAlias("pas-une-cle", "x"));
    assert(zb.setAlias(A, ""));  // suppression -> nom = modèle
    assert(std::strcmp(da->displayName(), "TH01") == 0 && !contains(cfg.zigbeeAliases(), "Salon"));
    assert(zb.setAlias(A, "Salon"));

    // 11. Trame sans IEEE (résolution en cours) puis rattachement à l'IEEE, sans doublon
    const size_t before = zb.deviceCount();
    Serial1.inject("{\"ieee\":null,\"src\":\"0x7777\",\"ep\":1,\"temp\":18.0,\"unit\":\"C\"}\n");
    pump(zb);
    assert(zb.deviceCount() == before + 1 && zb.findDevice("0x7777"));
    for (const auto& kv : mqtt.published) assert(!contains(kv.first, "0x7777"));
    Serial1.inject("{\"ieee\":\"00124b0000000777\",\"src\":\"0x7777\",\"ep\":1,\"hum\":55}\n");
    pump(zb);
    assert(zb.deviceCount() == before + 1 && !zb.findDevice("0x7777"));
    const ZigbeeDevice* dc = zb.findDevice("00124B0000000777");  // recherche insensible à la casse
    assert(dc && dc->hasIeee && std::fabs(dc->temp - 18.0f) < 0.001f && std::fabs(dc->hum - 55.0f) < 0.001f);
    assert(mqtt.has("homeassistant/sensor/ofv_zb_00124b0000000777_temperature/config"));

    // 12. Événements : device_joined / device_ready / device_left
    Serial1.inject("{\"event\":\"device_joined\",\"ieee\":\"00124b0000000888\",\"src\":\"0x8888\"}\n");
    Serial1.inject("{\"event\":\"device_ready\",\"ieee\":\"00124b0000000888\",\"src\":\"0x8888\",\"model\":\"SNZB-02\"}\n");
    pump(zb);
    const ZigbeeDevice* dd = zb.findDevice("00124b0000000888");
    assert(dd && dd->online && dd->ready && std::strcmp(dd->model, "SNZB-02") == 0);
    assert(mqtt.payload("frisquet/zigbee/00124b0000000888/availability") == "online");
    Serial1.inject("{\"event\":\"device_left\",\"ieee\":\"00124b0000000888\",\"src\":\"0x8888\"}\n");
    pump(zb);
    assert(!dd->online && mqtt.payload("frisquet/zigbee/00124b0000000888/availability") == "offline");
    assert(zb.rxEventCount() == 3);

    // 13. Commandes MQTT -> H2 (factory_reset jamais relayé)
    auto& cmdHandler = mqtt.handlers["frisquet/zigbee/cmd"];
    assert(cmdHandler);
    size_t frames = Serial1.txFrames.size();
    cmdHandler("devices");
    assert(Serial1.txFrames.size() == frames + 1 && Serial1.txFrames.back() == "{\"cmd\":\"devices\"}\n");
    cmdHandler(" status\n");
    assert(Serial1.txFrames.back() == "{\"cmd\":\"status\"}\n");
    cmdHandler("{\"cmd\":\"permit_join\",\"duration\":90}");
    assert(Serial1.txFrames.back() == "{\"cmd\":\"permit_join\",\"duration\":90}\n");
    cmdHandler("{\"cmd\":\"permit_join\",\"duration\":999}");
    assert(Serial1.txFrames.back() == "{\"cmd\":\"permit_join\",\"duration\":254}\n");
    frames = Serial1.txFrames.size();
    cmdHandler("factory_reset");
    cmdHandler("{\"cmd\":\"factory_reset\"}");
    cmdHandler("{\"cmd\":\"reboot\"}");
    cmdHandler("{pas du json");
    cmdHandler("{\"cmd\":\"permit_join\",\"duration\":true}");
    assert(Serial1.txFrames.size() == frames);
    for (const auto& f : Serial1.txFrames) {
        if (f.find("factory_reset") != std::string::npos) assert(f == "{\"cmd\":\"factory_reset\"}\n");
    }
    assert(zb.handleMqttCommand("{\"cmd\":\"devices\",\"duration\":5}"));  // durée ignorée hors permit_join
    assert(Serial1.txFrames.back() == "{\"cmd\":\"devices\"}\n");

    // 14. Reconnexion MQTT : discovery + états republiés
    mqtt.online = false;
    pump(zb, 2);
    mqtt.online = true;
    const unsigned discBefore = mqtt.published[discT].count;
    pump(zb);
    assert(mqtt.published[discT].count == discBefore + 1);

    // 15. Expiration : sonde B muette -> offline + zone 2 expirée ; A encore fraîche
    g_nowMs = 905000;                 // A rafraîchie, B (dernière trame à 10000) encore valide
    Serial1.inject(std::string("{\"ieee\":\"") + A + "\",\"src\":\"0xF5CE\",\"ep\":1,\"temp\":21.0,\"unit\":\"C\"}\n");
    pump(zb);
    assert(z2.expirations == 0);
    g_nowMs = 10000 + 900U * 1000U;   // B : 900 s sans trame -> expiration
    pump(zb);
    const std::string avB = std::string("frisquet/zigbee/") + B + "/availability";
    assert(!db->online && mqtt.payload(avB) == "offline");
    assert(z2.expirations == 1 && std::isnan(z2.ambient));
    assert(da->online && std::fabs(z1.ambient - 21.0f) < 0.001f);
    pump(zb);
    assert(z2.expirations == 1);  // une seule expiration
    // Retour de B : zone 2 réalimentée
    Serial1.inject(std::string("{\"ieee\":\"") + B + "\",\"src\":\"0x1A2B\",\"ep\":1,\"temp\":19.5,\"unit\":\"C\"}\n");
    pump(zb);
    assert(db->online && std::fabs(z2.ambient - 19.5f) < 0.001f && mqtt.payload(avB) == "online");

    // Changement de source vers une sonde sans mesure : la zone expire immédiatement
    cfg.zigbeeZoneSensor(2, "00124b0000000888");
    zb.syncZonesConfig();
    assert(z2.expirations == 2 && std::isnan(z2.ambient));

    // 15b. Fusion de sondes (min / max / moyenne) pour le satellite virtuel
    assert(ZigbeeUart::validZoneSource("auto") && ZigbeeUart::validZoneSource(A));
    assert(ZigbeeUart::validZoneSource((std::string("min:") + A + "," + B).c_str()));
    assert(ZigbeeUart::validZoneSource("avg:0xF5CE,default"));
    assert(ZigbeeUart::validZoneSource("max:0x0001,0x0002,0x0003,0x0004,0x0005,0x0006"));
    assert(!ZigbeeUart::validZoneSource("max:0x0001,0x0002,0x0003,0x0004,0x0005,0x0006,0x0007"));
    assert(!ZigbeeUart::validZoneSource((std::string("min:") + A).c_str()));            // une seule sonde
    assert(!ZigbeeUart::validZoneSource((std::string("min:") + A + "," + A).c_str()));  // doublon
    assert(!ZigbeeUart::validZoneSource((std::string("med:") + A + "," + B).c_str()));
    assert(!ZigbeeUart::validZoneSource((std::string("min:") + A + ",," + B).c_str()));
    assert(!ZigbeeUart::validZoneSource((std::string("min:") + A + "," + B + ",").c_str()));
    assert(!ZigbeeUart::validZoneSource((std::string("min:auto,") + B).c_str()));
    assert(!ZigbeeUart::validZoneSource("min:") && !ZigbeeUart::validZoneSource(nullptr));
    // A = 21.0 (905000), B = 19.5 (910000)
    const std::string fusMin = std::string("min:") + A + "," + B;
    const std::string fusMax = std::string("max:") + A + "," + B;
    const std::string fusAvg = std::string("avg:") + A + "," + B;
    cfg.zigbeeZoneSensor(2, fusMin.c_str());
    zb.syncZonesConfig();
    assert(std::fabs(z2.ambient - 19.5f) < 0.001f);
    assert(zb.zoneSourceValidCount(fusMin.c_str(), g_nowMs) == 2);
    assert(std::fabs(zb.sensorTemperature(fusMin.c_str(), g_nowMs) - 19.5f) < 0.001f);
    g_nowMs += 1000;
    Serial1.inject(std::string("{\"ieee\":\"") + B + "\",\"src\":\"0x1A2B\",\"ep\":1,\"temp\":22.0,\"unit\":\"C\"}\n");
    pump(zb);
    assert(std::fabs(z2.ambient - 21.0f) < 0.001f);   // B remonte : le minimum devient A
    cfg.zigbeeZoneSensor(2, fusMax.c_str());
    zb.syncZonesConfig();
    assert(std::fabs(z2.ambient - 22.0f) < 0.001f);
    cfg.zigbeeZoneSensor(2, fusAvg.c_str());
    zb.syncZonesConfig();
    assert(std::fabs(z2.ambient - 21.5f) < 0.001f);
    // Une sonde de la fusion expire : calcul sur les sondes restantes, sans expirer la zone
    const unsigned z2ExpBefore = z2.expirations;
    g_nowMs = 1800000;
    Serial1.inject(std::string("{\"ieee\":\"") + B + "\",\"src\":\"0x1A2B\",\"ep\":1,\"temp\":22.0,\"unit\":\"C\"}\n");
    pump(zb);
    assert(std::fabs(z2.ambient - 21.5f) < 0.001f);
    g_nowMs = 905000 + 900000;                        // A : 900 s sans mesure
    pump(zb);
    assert(zb.zoneSourceValidCount(fusAvg.c_str(), g_nowMs) == 1);
    assert(std::fabs(z2.ambient - 22.0f) < 0.001f && z2.expirations == z2ExpBefore);
    g_nowMs = 1800000 + 900000;                       // plus aucune sonde valide : zone expirée
    pump(zb);
    assert(zb.zoneSourceValidCount(fusAvg.c_str(), g_nowMs) == 0);
    assert(std::isnan(z2.ambient) && z2.expirations == z2ExpBefore + 1);
    assert(std::isnan(zb.sensorTemperature(fusAvg.c_str(), g_nowMs)));
    // Les sondes membres d'une fusion sont protégées de l'éviction (vérifié en 16)
    cfg.zigbeeZoneSensor(2, (std::string("min:00124b0000000888,") + B).c_str());
    zb.syncZonesConfig();

    // 16. Registre plein (12) : éviction de la moins récente non affectée à une zone
    for (int i = 0; i < 12; ++i) {
        char ieee[17];
        snprintf(ieee, sizeof(ieee), "ffff0000000000%02x", i);
        g_nowMs += 1000;
        Serial1.inject(std::string("{\"ieee\":\"") + ieee + "\",\"src\":\"0x00" + std::to_string(10 + i) + "\",\"temp\":20.0}\n");
        pump(zb);
    }
    assert(zb.deviceCount() == ZigbeeUart::kMaxDevices);
    assert(zb.evictedCount() > 0);
    assert(zb.findDevice(A));                     // affectée à la zone 1 : conservée
    assert(zb.findDevice("00124b0000000888"));    // affectée à la zone 2 : conservée
    assert(zb.findDevice(B));                     // membre de la fusion de la zone 2 : conservée
    assert(zb.findDevice("ffff00000000000b"));    // la plus récente est présente

    // 17. Expiration globale (mode auto) avec franchissement du rollover millis() 32 bits
    cfg.zigbeeZoneSensor(1, "auto");
    zb.syncZonesConfig();
    g_nowMs = 0xFFFFFF00U;
    Serial1.inject("{\"temp\":19.8,\"unit\":\"C\"}\n");
    pump(zb);
    assert(zb.hasValidTemperature(0xFFFFFF00U) && std::fabs(z1.ambient - 19.8f) < 0.001f);
    const unsigned z1Exp = z1.expirations;
    g_nowMs = 0xFFFFFF00U + 899U * 1000U;
    pump(zb);
    assert(zb.hasValidTemperature(g_nowMs) && !std::isnan(z1.ambient));
    g_nowMs = 0xFFFFFF00U + 900U * 1000U;
    pump(zb);
    assert(!zb.hasValidTemperature(g_nowMs) && zb.isExpired());
    assert(std::isnan(zb.currentTemperature(g_nowMs)));
    assert(std::isnan(z1.ambient) && z1.expirations == z1Exp + 1 && !mqtt.lastAvailability);

    // 18. Inversion dynamique RX/TX (19/20 <-> 20/19)
    const unsigned savesBefore = cfg.saves;
    assert(zb.swapPinsAndRestart());
    assert(Serial1.rx == 20 && Serial1.tx == 19 && cfg.saves == savesBefore + 1);

    puts("OK: ZigbeeUart multi-sondes, trames partielles, zones, expiration, MQTT/discovery, commandes et rollover");
    return 0;
}
'''

header = "\n".join(
    line for line in (ROOT / "src/ZigbeeUart.h").read_text().splitlines()
    if not line.startswith(("#pragma once", "#include"))
)
impl = "\n".join(
    line for line in (ROOT / "src/ZigbeeUart.cpp").read_text().splitlines()
    if not line.startswith('#include "ZigbeeUart.h"')
)

with tempfile.TemporaryDirectory(prefix="ofv-zigbee-uart-") as tmp:
    tmp_path = Path(tmp)
    (tmp_path / "ZigbeeUart.inc").write_text(header + "\n" + impl)
    cpp_path = tmp_path / "test.cpp"
    cpp_path.write_text(test_cpp)
    bin_path = tmp_path / "test"
    subprocess.run([
        "c++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
        "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
        "-I", str(tmp_path), "-I", str(ARDUINO_JSON_SRC),
        str(cpp_path), "-o", str(bin_path),
    ], check=True)
    subprocess.run([str(bin_path)], check=True)
