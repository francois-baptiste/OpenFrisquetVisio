"""Test natif ASan/UBSan du module ZigbeeUart (parseur, débordement, timeout, GPIO et commandes)."""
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
void warning(const String&) {}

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
struct MqttManager {
    MqttDevice dev;
    bool online = true;
    bool lastAvailability = false;
    float lastPublishedTemp = NAN;
    std::map<std::string, std::function<void(const String&)>> handlers;

    MqttDevice* getDevice(const char*) { return &dev; }
    bool connected() const { return online; }
    void registerEntity(MqttDevice&, MqttEntity&, bool) {}
    void removeEntityDiscovery(MqttDevice&, MqttEntity&) {}
    void onCommand(const MqttEntity& e, std::function<void(const String&)> cb) {
        handlers[e.commandTopic.full] = cb;
    }
    void publishAvailability(const MqttEntity&, bool avail) { lastAvailability = avail; }
    void publishState(const MqttEntity&, float v, uint8_t) { lastPublishedTemp = v; }
    static String compose(std::initializer_list<String> parts) {
        String out;
        for (const auto& p : parts) {
            if (!out.empty()) out += "/";
            out += p;
        }
        return out;
    }
};

struct Config {
    bool _zigbee = true;
    uint8_t _rx = 19, _tx = 20;
    bool _swap = false;
    uint16_t _timeout = 1800;
    uint8_t _zones = 0;
    bool _z1 = true, _z2 = true, _z3 = false;
    bool _sondeExt = false, _ds18 = false;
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

    // 2. Initialisation, statut auto au boot et commandes H2
    Config cfg;
    cfg.useZigbeeZone(1, true);
    MqttManager mqtt;
    Zone z1, z2, z3;
    ZigbeeUart zb(cfg, mqtt, z1, z2, z3);
    zb.begin();

    assert(zb.isInitialized() && Serial1.running);
    assert(Serial1.rx == 19 && Serial1.tx == 20 && Serial1.baud == 115200);
    assert(z1.zigbee && !z2.zigbee && !z3.zigbee);
    assert(Serial1.txFrames.size() == 1 && Serial1.txFrames.back() == "{\"cmd\":\"status\"}\n");

    assert(zb.sendCommand("permit_join"));
    assert(Serial1.txFrames.back() == "{\"cmd\":\"permit_join\"}\n");
    assert(zb.sendCommand("factory_reset"));
    assert(Serial1.txFrames.back() == "{\"cmd\":\"factory_reset\"}\n");
    assert(!zb.sendCommand("reboot"));
    assert(!zb.sendCommand(nullptr));

    // 3. Logs de démarrage H2, octets parasites, débordement de ligne et trames JSON valides
    Serial1.inject("ESP-ROM:esp32h2-20221101\r\n");
    Serial1.inject("I (312) ZIGBEE: Coordinator started\n");
    Serial1.inject(std::string(400, 'X') + "\n"); // Débordement > 255 octets
    Serial1.inject(std::string("\xFE\x00", 2) + "{\"temp\":20.54,\"unit\":\"C\"}\n");
    g_nowMs = 5000;
    zb.loop(); // Traite jusqu'à 256 octets par tour (non-bloquant)
    zb.loop();
    zb.loop();

    assert(zb.overflowCount() == 1);
    assert(zb.ignoredLines() == 2);
    assert(zb.rxTempCount() == 1);
    assert(zb.hasValidTemperature(5000));
    assert(std::fabs(zb.currentTemperature(5000) - 20.54f) < 0.001f);
    assert(std::fabs(z1.ambient - 20.5f) < 0.001f);
    assert(mqtt.lastAvailability && std::fabs(mqtt.lastPublishedTemp - 20.5f) < 0.001f);

    // 4. Bornes réalistes (-30..+60 °C) et types invalides
    Serial1.inject("{\"temp\":-30.0,\"unit\":\"C\"}\n");
    Serial1.inject("{\"temp\":60.0}\n");
    Serial1.inject("{\"temp\":-30.1,\"unit\":\"C\"}\n");
    Serial1.inject("{\"temp\":60.1,\"unit\":\"C\"}\n");
    Serial1.inject("{\"temp\":\"21.0\",\"unit\":\"C\"}\n");
    Serial1.inject("{\"temp\":true}\n");
    Serial1.inject("{\"temp\":70.0,\"unit\":\"F\"}\n");
    g_nowMs = 6000;
    zb.loop();
    zb.loop();
    assert(zb.rxTempCount() == 3);
    assert(zb.invalidTempCount() == 5);
    assert(std::fabs(zb.currentTemperature(6000) - 60.0f) < 0.001f);

    // 5. Capture de réponse status H2 sans écraser la température
    Serial1.inject("{\"status\":\"ok\",\"devices\":2,\"permit_join\":true}\n");
    g_nowMs = 7000;
    zb.loop();
    assert(zb.rxStatusCount() >= 1);
    assert(std::strstr(zb.lastStatus(), "\"devices\":2") != nullptr);
    assert(std::fabs(zb.currentTemperature(7000) - 60.0f) < 0.001f);

    // 5b. Trame multi-sondes (CONFIG_APP_JSON_INCLUDE_SOURCE) : "src"/"ep" ne sont pas un status
    {
        const unsigned statusBefore = zb.rxStatusCount();
        Serial1.inject("{\"temp\":22.8,\"unit\":\"C\",\"src\":\"0xF5CE\",\"ep\":1}\n");
        zb.loop();
        assert(zb.rxStatusCount() == statusBefore);
        assert(std::fabs(zb.currentTemperature(g_nowMs) - 22.8f) < 0.001f);
    }

    // 6. Expiration après timeout (y compris franchissement rollover millis() 32 bits)
    g_nowMs = 0xFFFFFF00U;
    Serial1.inject("{\"temp\":19.8,\"unit\":\"C\"}\n");
    zb.loop();
    assert(zb.hasValidTemperature(0xFFFFFF00U));
    g_nowMs = 0xFFFFFF00U + 1799U * 1000U; // 1799 s < 1800 s (avec débordement uint32_t)
    zb.loop();
    assert(zb.hasValidTemperature(g_nowMs) && !std::isnan(z1.ambient));
    g_nowMs = 0xFFFFFF00U + 1800U * 1000U; // Expiration exacte à 1800 s
    zb.loop();
    assert(!zb.hasValidTemperature(g_nowMs) && zb.isExpired());
    assert(std::isnan(zb.currentTemperature(g_nowMs)));
    assert(std::isnan(z1.ambient) && z1.expirations == 1 && !mqtt.lastAvailability);

    // 7. Inversion dynamique RX/TX (19/20 <-> 20/19)
    assert(zb.swapPinsAndRestart());
    assert(Serial1.rx == 20 && Serial1.tx == 19 && cfg.saves == 1);

    puts("OK: ZigbeeUart non-blocking parser, overflow, bounds, H2 status, rollover timeout and pin swap");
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
