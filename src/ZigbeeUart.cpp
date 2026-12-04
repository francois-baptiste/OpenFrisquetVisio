#include "ZigbeeUart.h"
#include <algorithm>
#include <cstring>
#include <cmath>
#include <strings.h>

#if defined(ESP32)
#include <driver/gpio.h>
#if defined(CONFIG_IDF_TARGET_ESP32S3)
#include "soc/usb_serial_jtag_reg.h"
#endif
#endif

namespace {

constexpr uint32_t kForceZoneStamp = 0xFFFFFFFFUL;  // réévaluer la zone (changement de source)
constexpr uint8_t kAllMetrics[] = {
    ZigbeeDevice::TEMP, ZigbeeDevice::HUM, ZigbeeDevice::PRESS, ZigbeeDevice::BATT, ZigbeeDevice::VOLT};

void copyBounded(char* dst, size_t size, const char* src) {
    if (!dst || size == 0) return;
    size_t n = 0;
    if (src) {
        for (; src[n] && n + 1 < size; ++n) {
            const unsigned char c = static_cast<unsigned char>(src[n]);
            dst[n] = c < 0x20 ? ' ' : static_cast<char>(c);
        }
    }
    dst[n] = '\0';
}

bool isHex(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

bool validShortAddr(const char* s) {
    if (!s || s[0] != '0' || (s[1] != 'x' && s[1] != 'X')) return false;
    for (int i = 2; i < 6; ++i) {
        if (!isHex(s[i])) return false;
    }
    return s[6] == '\0';
}

// Nombre JSON strict (les chaînes et booléens sont refusés).
bool jsonNumber(JsonVariantConst v, float& out) {
    if (v.isNull() || v.is<bool>() || v.is<const char*>()) return false;
    if (!(v.is<float>() || v.is<double>() || v.is<long>())) return false;
    out = v.as<float>();
    return std::isfinite(out);
}

double round2(float v) { return std::round(static_cast<double>(v) * 100.0) / 100.0; }

String serialize(const JsonDocument& doc) {
    char buf[1024];
    const size_t n = serializeJson(doc, buf, sizeof(buf));
    if (n == 0 || n >= sizeof(buf) - 1) return String();
    return String(buf);
}

}  // namespace

ZigbeeUart::ZigbeeUart(Config& cfg, MqttManager& mqtt, Zone& z1, Zone& z2, Zone& z3)
    : _cfg(cfg), _mqtt(mqtt), _zones{&z1, &z2, &z3} {}

bool ZigbeeUart::validPins(uint8_t rxPin, uint8_t txPin, bool ds18b20Active) {
    if (rxPin == txPin) return false;

#if defined(BOARD_TTGO_LORA32)
    // ESP32 classique : GPIO 34..39 entrée seule, 6..11 flash SPI, 1/3 UART0, pins radio SX1276.
    if (rxPin > 39 || txPin > 33) return false;
    if ((rxPin >= 6 && rxPin <= 11) || (txPin >= 6 && txPin <= 11)) return false;
    const uint8_t reserved[] = {0, 1, 3, 5, 18, 19, 23, 26, 27, 33};
    for (uint8_t p : reserved) {
        if (rxPin == p || txPin == p) return false;
    }
    if (ds18b20Active && (rxPin == DS18B20_PIN || txPin == DS18B20_PIN)) return false;
#else
    // ESP32-S3 (Heltec V3 / V4) : GPIO 0..48, 22..25 inexistants, 26..32 flash/PSRAM.
    if (rxPin > 48 || txPin > 48) return false;
    if ((rxPin >= 22 && rxPin <= 32) || (txPin >= 22 && txPin <= 32)) return false;
    // Exclure BOOT(0), SX1262 SPI/IRQ (8..14), OLED/Vext (17, 18, 21, 36), UART0 CP2102 (43, 44), strapping (45, 46).
    const uint8_t reserved[] = {0, 8, 9, 10, 11, 12, 13, 14, 17, 18, 21, 36, 43, 44, 45, 46};
    for (uint8_t p : reserved) {
        if (rxPin == p || txPin == p) return false;
    }
#if defined(WIFI_LORA_32_V4)
    const uint8_t v4FemPins[] = {2, 5, 7, 46};
    for (uint8_t p : v4FemPins) {
        if (rxPin == p || txPin == p) return false;
    }
#endif
    if (ds18b20Active && (rxPin == DS18B20_PIN || txPin == DS18B20_PIN)) return false;
#endif

#if defined(ESP32)
    if (!GPIO_IS_VALID_GPIO(rxPin) || !GPIO_IS_VALID_OUTPUT_GPIO(txPin)) return false;
#endif
    return true;
}


bool ZigbeeUart::validCommand(const char* cmd) {
    if (!cmd) return false;
    return strcmp(cmd, "status") == 0
        || strcmp(cmd, "devices") == 0
        || strcmp(cmd, "permit_join") == 0
        || strcmp(cmd, "factory_reset") == 0;
}

bool ZigbeeUart::validIeee(const char* ieee) {
    if (!ieee) return false;
    for (int i = 0; i < 16; ++i) {
        if (!isHex(ieee[i])) return false;
    }
    return ieee[16] == '\0';
}

bool ZigbeeUart::validSensorKey(const char* key) {
    if (!key) return false;
    return strcmp(key, "auto") == 0 || strcmp(key, "default") == 0 || validIeee(key) || validShortAddr(key);
}

namespace {

enum class FusionOp : uint8_t { NONE, MIN, MAX, AVG };

struct FusionSpec {
    FusionOp op = FusionOp::NONE;
    uint8_t count = 0;
    char keys[ZigbeeUart::kMaxFusionSensors][17] = {};
};

// "min:k1,k2" / "max:..." / "avg:..." : 2 à kMaxFusionSensors clés de sonde distinctes (pas "auto").
bool parseFusion(const char* source, FusionSpec& spec) {
    spec = FusionSpec();
    if (!source) return false;
    if (strncmp(source, "min:", 4) == 0) spec.op = FusionOp::MIN;
    else if (strncmp(source, "max:", 4) == 0) spec.op = FusionOp::MAX;
    else if (strncmp(source, "avg:", 4) == 0) spec.op = FusionOp::AVG;
    else return false;

    const char* p = source + 4;
    for (;;) {
        const char* comma = strchr(p, ',');
        const size_t len = comma ? static_cast<size_t>(comma - p) : strlen(p);
        if (len == 0 || len > 16 || spec.count >= ZigbeeUart::kMaxFusionSensors) return false;
        char key[17];
        memcpy(key, p, len);
        key[len] = '\0';
        if (strcmp(key, "auto") == 0 || !ZigbeeUart::validSensorKey(key)) return false;
        for (uint8_t i = 0; i < spec.count; ++i) {
            if (strcasecmp(spec.keys[i], key) == 0) return false;
        }
        memcpy(spec.keys[spec.count++], key, len + 1);
        if (!comma) break;
        p = comma + 1;
    }
    return spec.count >= 2;
}

uint8_t popcount8(uint8_t v) {
    uint8_t n = 0;
    for (; v; v &= static_cast<uint8_t>(v - 1)) ++n;
    return n;
}

}  // namespace

bool ZigbeeUart::validZoneSource(const char* source) {
    FusionSpec spec;
    return validSensorKey(source) || parseFusion(source, spec);
}

// ---------------------------------------------------------------------------
// Zones
// ---------------------------------------------------------------------------

void ZigbeeUart::syncZonesConfig() {
    const bool active = _cfg.useZigbee();
    const bool zoneOn[3] = {_cfg.useZone1(), _cfg.useZone2(), _cfg.useZone3()};
    for (uint8_t i = 0; i < 3; ++i) {
        _zones[i]->setSondeZigbee(active && zoneOn[i] && _cfg.useZigbeeZone(i + 1));
        if (_mqttReady) {
            // Changement de configuration à chaud : réappliquer ou expirer selon la nouvelle source.
            _zoneTempStamp[i] = kForceZoneStamp;
            _zoneExpired[i] = false;
            _zoneMask[i] = 0;
        }
    }
    propagateZones(millis());
}

bool ZigbeeUart::evaluateZoneSource(const char* source, uint32_t nowMs, float& temperature, uint32_t& stamp,
                                    uint8_t& mask) const {
    temperature = NAN;
    stamp = 0;
    mask = 0;
    if (!source || strcmp(source, "auto") == 0) {
        if (!hasValidTemperature(nowMs)) return false;
        temperature = _lastTemperature;
        stamp = _lastTempMs;
        mask = 1;
        return true;
    }

    FusionSpec spec;
    if (!parseFusion(source, spec)) {
        const ZigbeeDevice* d = findDevice(source);
        if (!d || !sensorValid(*d, nowMs)) return false;
        temperature = d->temp;
        stamp = d->lastTempMs;
        mask = 1;
        return true;
    }

    // Fusion : seules les sondes encore valides participent ; l'horodatage retenu est celui
    // de la mesure la plus récente, pour réappliquer la zone à chaque nouvelle mesure d'un membre.
    float acc = 0.0f;
    uint8_t n = 0;
    uint32_t newestAge = 0;
    for (uint8_t i = 0; i < spec.count; ++i) {
        const ZigbeeDevice* d = findDevice(spec.keys[i]);
        if (!d || !sensorValid(*d, nowMs)) continue;
        const uint32_t age = nowMs - d->lastTempMs;
        if (n == 0 || age < newestAge) {
            newestAge = age;
            stamp = d->lastTempMs;
        }
        if (n == 0) acc = d->temp;
        else if (spec.op == FusionOp::MIN) acc = std::min(acc, d->temp);
        else if (spec.op == FusionOp::MAX) acc = std::max(acc, d->temp);
        else acc += d->temp;
        ++n;
        mask |= static_cast<uint8_t>(1U << i);
    }
    if (n == 0) return false;
    temperature = spec.op == FusionOp::AVG ? acc / n : acc;
    return true;
}

float ZigbeeUart::sensorTemperature(const char* source, uint32_t nowMs) const {
    float temperature;
    uint32_t stamp;
    uint8_t mask;
    return evaluateZoneSource(source, nowMs, temperature, stamp, mask) ? temperature : NAN;
}

uint8_t ZigbeeUart::zoneSourceValidCount(const char* source, uint32_t nowMs) const {
    float temperature;
    uint32_t stamp;
    uint8_t mask;
    evaluateZoneSource(source, nowMs, temperature, stamp, mask);
    return popcount8(mask);
}

bool ZigbeeUart::sensorUsedByZone(const char* key) const {
    if (!key || !key[0]) return false;
    for (uint8_t z = 1; z <= 3; ++z) {
        const char* source = _cfg.zigbeeZoneSensor(z).c_str();
        if (strcasecmp(source, key) == 0) return true;
        FusionSpec spec;
        if (!parseFusion(source, spec)) continue;
        for (uint8_t i = 0; i < spec.count; ++i) {
            if (strcasecmp(spec.keys[i], key) == 0) return true;
        }
    }
    return false;
}

void ZigbeeUart::propagateZones(uint32_t nowMs) {
    if (!_cfg.useZigbee()) return;
    const bool zoneOn[3] = {_cfg.useZone1(), _cfg.useZone2(), _cfg.useZone3()};
    for (uint8_t i = 0; i < 3; ++i) {
        if (!zoneOn[i] || !_cfg.useZigbeeZone(i + 1)) continue;
        const String& source = _cfg.zigbeeZoneSensor(i + 1);
        float temperature = NAN;
        uint32_t stamp = 0;
        uint8_t mask = 0;
        const bool valid = evaluateZoneSource(source.c_str(), nowMs, temperature, stamp, mask);

        if (valid) {
            if (stamp != _zoneTempStamp[i] || mask != _zoneMask[i]) {
                if (_zoneMask[i] != 0 && mask != _zoneMask[i]) {
                    info("[ZIGBEE] Zone %u : fusion '%s' calculée sur %u sonde(s) valide(s).",
                         static_cast<unsigned>(i + 1), source.c_str(), static_cast<unsigned>(popcount8(mask)));
                }
                _zones[i]->actualiserAmbianteZigbee(temperature);
                _zoneTempStamp[i] = stamp;
                _zoneMask[i] = mask;
                _zoneExpired[i] = false;
            }
        } else if (!_zoneExpired[i] && _zoneTempStamp[i] != 0) {
            _zones[i]->expirerAmbianteZigbee();
            _zoneExpired[i] = true;
            _zoneMask[i] = 0;
            warning(String("[ZIGBEE] Zone ") + String(static_cast<unsigned>(i + 1))
                    + " : aucune mesure valide de la source '" + source + "', température ambiante expirée.");
        }
    }
}

// ---------------------------------------------------------------------------
// Registre des sondes
// ---------------------------------------------------------------------------

size_t ZigbeeUart::deviceCount() const {
    size_t n = 0;
    for (const auto& d : _devices) n += d.used ? 1 : 0;
    return n;
}

const ZigbeeDevice* ZigbeeUart::deviceAt(size_t index) const {
    for (const auto& d : _devices) {
        if (!d.used) continue;
        if (index == 0) return &d;
        --index;
    }
    return nullptr;
}

const ZigbeeDevice* ZigbeeUart::findDevice(const char* key) const {
    if (!key || !key[0]) return nullptr;
    for (const auto& d : _devices) {
        if (d.used && strcasecmp(d.key, key) == 0) return &d;
    }
    return nullptr;
}

ZigbeeDevice* ZigbeeUart::findMutable(const char* key) {
    return const_cast<ZigbeeDevice*>(findDevice(key));
}

void ZigbeeUart::loadAlias(ZigbeeDevice& d) const {
    d.alias[0] = '\0';
    JsonDocument doc;
    const String& json = _cfg.zigbeeAliases();
    if (deserializeJson(doc, json.c_str(), json.length()) || !doc.is<JsonObjectConst>()) return;
    for (JsonPairConst kv : doc.as<JsonObjectConst>()) {
        if (strcasecmp(kv.key().c_str(), d.key) == 0 && kv.value().is<const char*>()) {
            copyBounded(d.alias, sizeof(d.alias), kv.value().as<const char*>());
            return;
        }
    }
}

ZigbeeDevice* ZigbeeUart::upsertDevice(const char* ieee, const char* src, uint32_t nowMs) {
    const bool hasIeee = validIeee(ieee);
    const bool hasSrc = validShortAddr(src);
    char key[17];
    if (hasIeee) {
        for (int i = 0; i < 16; ++i) {
            const char c = ieee[i];
            key[i] = (c >= 'A' && c <= 'F') ? static_cast<char>(c - 'A' + 'a') : c;
        }
        key[16] = '\0';
    } else {
        copyBounded(key, sizeof(key), hasSrc ? src : "default");
    }

    ZigbeeDevice* d = findMutable(key);
    if (!d && hasIeee && hasSrc) {
        // Trame reçue plus tôt sans IEEE (résolution en cours côté H2) : rattacher l'entrée.
        ZigbeeDevice* pending = findMutable(src);
        if (pending && !pending->hasIeee) {
            d = pending;
            copyBounded(d->key, sizeof(d->key), key);
            d->hasIeee = true;
            d->discovered = 0;
            d->mqttDirty = true;
            loadAlias(*d);
        }
    }

    if (!d) {
        for (auto& slot : _devices) {
            if (!slot.used) { d = &slot; break; }
        }
        if (!d) {
            // Registre plein : oublier la sonde entendue le moins récemment, en épargnant celles affectées à une zone.
            ZigbeeDevice* victim = nullptr;
            for (int pass = 0; pass < 2 && !victim; ++pass) {
                for (auto& slot : _devices) {
                    if (pass == 0 && sensorUsedByZone(slot.key)) continue;
                    if (!victim || (nowMs - slot.lastSeenMs) > (nowMs - victim->lastSeenMs)) victim = &slot;
                }
            }
            d = victim;
            ++_evictedCount;
            warning(String("[ZIGBEE] Registre plein (") + String(static_cast<unsigned>(kMaxDevices))
                    + " sondes) : sonde " + d->key + " oubliée.");
        }
        *d = ZigbeeDevice();
        d->used = true;
        d->hasIeee = hasIeee;
        copyBounded(d->key, sizeof(d->key), key);
        loadAlias(*d);
        info("[ZIGBEE] Nouvelle sonde enregistrée : %s", d->key);
    }

    if (hasSrc && strcmp(d->src, src) != 0) {
        copyBounded(d->src, sizeof(d->src), src);
        d->mqttDirty = true;
    }
    return d;
}

bool ZigbeeUart::setAlias(const char* key, const char* alias) {
    if (!key || !validSensorKey(key) || strcmp(key, "auto") == 0) return false;
    if (!alias) alias = "";
    if (strlen(alias) > kMaxAliasLen) return false;

    JsonDocument doc;
    const String& current = _cfg.zigbeeAliases();
    if (deserializeJson(doc, current.c_str(), current.length()) || !doc.is<JsonObject>()) {
        doc.to<JsonObject>();
    }
    JsonObject obj = doc.as<JsonObject>();

    char normalized[17];
    copyBounded(normalized, sizeof(normalized), key);
    if (validIeee(normalized)) {
        for (char& c : normalized) c = (c >= 'A' && c <= 'F') ? static_cast<char>(c - 'A' + 'a') : c;
    }

    obj.remove(normalized);
    if (alias[0]) {
        if (obj.size() >= 24) return false;
        char clean[kMaxAliasLen + 1];
        copyBounded(clean, sizeof(clean), alias);
        obj[normalized] = clean;
    }
    const String json = serialize(doc);
    if (json.isEmpty()) return false;
    _cfg.zigbeeAliases(json);
    _cfg.save();

    if (ZigbeeDevice* d = findMutable(normalized)) {
        loadAlias(*d);
        d->discovered = 0;  // republier le nom du device Home Assistant
        d->mqttDirty = true;
    }
    return true;
}

// ---------------------------------------------------------------------------
// MQTT : entités historiques + passerelle multi-sondes
// ---------------------------------------------------------------------------

String ZigbeeUart::mqttBaseTopic() const {
    MqttDevice* device = _mqtt.getDevice("openFrisquetVisio");
    return device ? device->baseTopic : String("frisquet");
}

String ZigbeeUart::deviceTopic(const ZigbeeDevice& d, const char* leaf) const {
    return MqttManager::compose({mqttBaseTopic(), "zigbee", d.key, leaf});
}

const char* ZigbeeUart::metricName(uint8_t metric) {
    switch (metric) {
        case ZigbeeDevice::TEMP: return "temperature";
        case ZigbeeDevice::HUM: return "humidity";
        case ZigbeeDevice::PRESS: return "pressure";
        case ZigbeeDevice::BATT: return "battery";
        case ZigbeeDevice::VOLT: return "voltage";
        default: return nullptr;
    }
}

String ZigbeeUart::discoveryTopic(const ZigbeeDevice& d, uint8_t metric) {
    return String("homeassistant/sensor/ofv_zb_") + d.key + "_" + metricName(metric) + "/config";
}

String ZigbeeUart::buildStateJson(const ZigbeeDevice& d) const {
    JsonDocument doc;
    doc["ieee"] = d.key;
    doc["name"] = d.displayName();
    if (d.model[0]) doc["model"] = d.model;
    if (d.manuf[0]) doc["manufacturer"] = d.manuf;
    if (d.src[0]) doc["src"] = d.src;
    if (!std::isnan(d.temp)) doc["temp"] = round2(d.temp);
    if (!std::isnan(d.hum)) doc["hum"] = round2(d.hum);
    if (!std::isnan(d.press)) doc["press"] = round2(d.press);
    if (d.batt >= 0) doc["batt"] = d.batt;
    if (d.volt >= 0) doc["volt"] = d.volt;
    return serialize(doc);
}

String ZigbeeUart::buildDiscoveryJson(const ZigbeeDevice& d, uint8_t metric) const {
    const char* name = metricName(metric);
    if (!name) return String();
    const String uid = String("ofv_zb_") + d.key + "_" + name;

    JsonDocument doc;
    doc["unique_id"] = uid;
    doc["state_topic"] = deviceTopic(d, "state");
    doc["availability_topic"] = deviceTopic(d, "availability");
    doc["state_class"] = "measurement";
    switch (metric) {
        case ZigbeeDevice::TEMP:
            doc["name"] = "Température";
            doc["device_class"] = "temperature";
            doc["unit_of_measurement"] = "°C";
            doc["value_template"] = "{{ value_json.temp }}";
            break;
        case ZigbeeDevice::HUM:
            doc["name"] = "Humidité";
            doc["device_class"] = "humidity";
            doc["unit_of_measurement"] = "%";
            doc["value_template"] = "{{ value_json.hum }}";
            break;
        case ZigbeeDevice::PRESS:
            doc["name"] = "Pression";
            doc["device_class"] = "atmospheric_pressure";
            doc["unit_of_measurement"] = "hPa";
            doc["value_template"] = "{{ value_json.press }}";
            break;
        case ZigbeeDevice::BATT:
            doc["name"] = "Batterie";
            doc["device_class"] = "battery";
            doc["unit_of_measurement"] = "%";
            doc["entity_category"] = "diagnostic";
            doc["value_template"] = "{{ value_json.batt }}";
            break;
        case ZigbeeDevice::VOLT:
            doc["name"] = "Tension pile";
            doc["device_class"] = "voltage";
            doc["unit_of_measurement"] = "mV";
            doc["entity_category"] = "diagnostic";
            doc["value_template"] = "{{ value_json.volt }}";
            break;
    }

    JsonObject dev = doc["device"].to<JsonObject>();
    dev["identifiers"].to<JsonArray>().add(String("ofv_zb_") + d.key);
    dev["name"] = d.displayName();
    dev["model"] = d.model[0] ? d.model : "Sonde Zigbee";
    if (d.manuf[0]) dev["manufacturer"] = d.manuf;
    dev["via_device"] = "openFrisquetVisio";
    return serialize(doc);
}

void ZigbeeUart::initMqtt() {
    MqttDevice* device = _mqtt.getDevice("openFrisquetVisio");
    if (!device) return;

    _mqttEntities.temperature.id = "temperatureZigbee";
    _mqttEntities.temperature.name = "Température sonde Zigbee";
    _mqttEntities.temperature.component = "sensor";
    _mqttEntities.temperature.stateTopic = MqttTopic(
        MqttManager::compose({device->baseTopic, "zigbee", "temperature"}), 0, true);
    _mqttEntities.temperature.availabilityTopic = MqttTopic(
        MqttManager::compose({device->baseTopic, "zigbee", "availability"}), 0, true);
    _mqttEntities.temperature.set("device_class", "temperature");
    _mqttEntities.temperature.set("state_class", "measurement");
    _mqttEntities.temperature.set("unit_of_measurement", "°C");

    _mqttEntities.permitJoin.id = "zigbeePermitJoin";
    _mqttEntities.permitJoin.name = "Appairage Zigbee (Permit Join)";
    _mqttEntities.permitJoin.component = "button";
    _mqttEntities.permitJoin.commandTopic = MqttTopic(
        MqttManager::compose({device->baseTopic, "zigbee", "permitJoin", "set"}), 0, false);
    _mqttEntities.permitJoin.set("icon", "mdi:zigbee");
    _mqttEntities.permitJoin.set("entity_category", "config");

    _mqttEntities.statusBtn.id = "zigbeeStatus";
    _mqttEntities.statusBtn.name = "Statut coordinateur Zigbee";
    _mqttEntities.statusBtn.component = "button";
    _mqttEntities.statusBtn.commandTopic = MqttTopic(
        MqttManager::compose({device->baseTopic, "zigbee", "status", "set"}), 0, false);
    _mqttEntities.statusBtn.set("icon", "mdi:refresh");
    _mqttEntities.statusBtn.set("entity_category", "diagnostic");

    if (_cfg.useZigbee()) {
        _mqtt.registerEntity(*device, _mqttEntities.temperature, true);
        _mqtt.registerEntity(*device, _mqttEntities.permitJoin, true);
        _mqtt.onCommand(_mqttEntities.permitJoin, [this](const String&) {
            sendCommand("permit_join");
        });
        _mqtt.registerEntity(*device, _mqttEntities.statusBtn, true);
        _mqtt.onCommand(_mqttEntities.statusBtn, [this](const String&) {
            sendCommand("status");
        });
        // Commandes texte/JSON relayées vers le H2 (factory_reset toujours refusé).
        _mqtt.onCommand(MqttTopic(MqttManager::compose({device->baseTopic, "zigbee", "cmd"}), 0, false),
                        [this](const String& payload) { handleMqttCommand(payload); });
        _mqtt.publishAvailability(_mqttEntities.temperature, hasValidTemperature(millis()));
    } else {
        _mqtt.removeEntityDiscovery(*device, _mqttEntities.temperature);
        _mqtt.removeEntityDiscovery(*device, _mqttEntities.permitJoin);
        _mqtt.removeEntityDiscovery(*device, _mqttEntities.statusBtn);
    }
    _mqttReady = true;
}

void ZigbeeUart::publishLegacyMqtt(bool available) {
    if (!_mqttReady || !_cfg.useZigbee()) return;
    _mqtt.publishAvailability(_mqttEntities.temperature, available);
    if (available && !std::isnan(_lastTemperature)) {
        _mqtt.publishState(_mqttEntities.temperature, std::round(_lastTemperature * 10.0f) / 10.0f, 1);
    }
}

void ZigbeeUart::publishDeviceAvailability(const ZigbeeDevice& d) {
    _mqtt.publish(deviceTopic(d, "availability"), d.online ? "online" : "offline", true);
}

void ZigbeeUart::publishDeviceMqtt(ZigbeeDevice& d) {
    d.mqttDirty = false;
    if (!d.hasIeee) return;  // pas d'entité Home Assistant sans identifiant stable
    for (uint8_t metric : kAllMetrics) {
        if (!(d.metrics & metric) || (d.discovered & metric)) continue;
        const String payload = buildDiscoveryJson(d, metric);
        if (!payload.isEmpty() && _mqtt.publish(discoveryTopic(d, metric), payload, true)) {
            d.discovered |= metric;
        }
    }
    const String state = buildStateJson(d);
    if (!state.isEmpty()) _mqtt.publish(deviceTopic(d, "state"), state, true);
    publishDeviceAvailability(d);
}

void ZigbeeUart::publishCoordinatorStatus(const char* json, bool retain) {
    if (!_mqttReady || !_cfg.useZigbee() || !_mqtt.connected()) return;
    _mqtt.publish(MqttManager::compose({mqttBaseTopic(), "zigbee", "coordinator", "status"}), json, retain);
}

void ZigbeeUart::markAllMqttDirty() {
    for (auto& d : _devices) {
        if (!d.used) continue;
        d.discovered = 0;
        d.mqttDirty = true;
    }
}

bool ZigbeeUart::handleMqttCommand(const String& payload) {
    char cmd[24] = {};
    int duration = -1;
    size_t start = 0;
    while (start < payload.length() && (payload[start] == ' ' || payload[start] == '\t'
                                        || payload[start] == '\r' || payload[start] == '\n')) {
        ++start;
    }
    if (start < payload.length() && payload[start] == '{') {
        JsonDocument doc;
        if (payload.length() > 256 || deserializeJson(doc, payload.c_str() + start, payload.length() - start)
            || !doc["cmd"].is<const char*>()) {
            warning(String("[ZIGBEE] Commande MQTT illisible ignorée."));
            return false;
        }
        copyBounded(cmd, sizeof(cmd), doc["cmd"].as<const char*>());
        if (!doc["duration"].isNull()) {
            if (!doc["duration"].is<long>() || doc["duration"].is<bool>()) {
                warning(String("[ZIGBEE] Durée permit_join MQTT invalide."));
                return false;
            }
            const long v = doc["duration"].as<long>();
            duration = v < 0 ? 0 : (v > 254 ? 254 : static_cast<int>(v));
        }
    } else {
        size_t n = 0;
        for (size_t i = start; i < payload.length() && n + 1 < sizeof(cmd); ++i) {
            const char c = payload[i];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') break;
            cmd[n++] = c;
        }
        cmd[n] = '\0';
    }

    if (strcmp(cmd, "factory_reset") == 0) {
        warning(String("[ZIGBEE] factory_reset refusé depuis MQTT (portail web uniquement)."));
        return false;
    }
    if (strcmp(cmd, "status") != 0 && strcmp(cmd, "devices") != 0 && strcmp(cmd, "permit_join") != 0) {
        warning(String("[ZIGBEE] Commande MQTT inconnue ignorée : ") + cmd);
        return false;
    }
    if (duration >= 0 && strcmp(cmd, "permit_join") != 0) duration = -1;
    return sendCommand(cmd, duration);
}

// ---------------------------------------------------------------------------
// UART
// ---------------------------------------------------------------------------

void ZigbeeUart::begin() {
    syncZonesConfig();
    initMqtt();
    reconfigure();
}

bool ZigbeeUart::reconfigure() {
    if (_initialized) {
        Serial1.end();
        _initialized = false;
    }
    _lineLen = 0;
    _lineOverflow = false;

    if (!_cfg.useZigbee()) {
        info("[ZIGBEE] Module UART1 désactivé.");
        if (_mqttReady) publishLegacyMqtt(false);
        return true;
    }

    const uint8_t rxPin = actualRxPin();
    const uint8_t txPin = actualTxPin();
    const bool ds18Active = _cfg.useSondeExterieure() && _cfg.useDS18B20();
    if (!validPins(rxPin, txPin, ds18Active)) {
        error("[ZIGBEE] Broches UART1 invalides ou réservées (RX=%u, TX=%u) : initialisation ignorée.", rxPin, txPin);
        return false;
    }

#if defined(CONFIG_IDF_TARGET_ESP32S3)
    // Sur ESP32-S3, GPIO19 (D-) et GPIO20 (D+) activent par défaut le PHY USB_SERIAL_JTAG
    // et la résistance de pull-up D+ interne : les désactiver proprement avant UART1.
    if (rxPin == 19 || rxPin == 20 || txPin == 19 || txPin == 20) {
        CLEAR_PERI_REG_MASK(USB_SERIAL_JTAG_CONF0_REG, USB_SERIAL_JTAG_USB_PAD_ENABLE | USB_SERIAL_JTAG_DP_PULLUP);
        SET_PERI_REG_MASK(USB_SERIAL_JTAG_CONF0_REG, USB_SERIAL_JTAG_PAD_PULL_OVERRIDE);
    }
#endif

    Serial1.setRxBufferSize(kRxBufferSize);
    Serial1.begin(kBaudRate, SERIAL_8N1, static_cast<int8_t>(rxPin), static_cast<int8_t>(txPin));
    _initialized = true;

    info("[ZIGBEE] UART1 prêt à %lu bauds (RX=GPIO%u, TX=GPIO%u%s, expiration=%u s).",
         static_cast<unsigned long>(kBaudRate), rxPin, txPin,
         _cfg.zigbeeSwapPins() ? ", RX/TX inversés" : "",
         static_cast<unsigned>(_cfg.zigbeeTimeoutSec()));

    // Demandes initiales non-bloquantes : statut du coordinateur puis liste des sondes connues.
    sendCommand("status");
    sendCommand("devices");
    return true;
}

bool ZigbeeUart::swapPinsAndRestart() {
    _cfg.zigbeeSwapPins(!_cfg.zigbeeSwapPins());
    const bool ok = reconfigure();
    if (!ok) {
        _cfg.zigbeeSwapPins(!_cfg.zigbeeSwapPins());
        reconfigure();
        return false;
    }
    _cfg.save();
    return true;
}

bool ZigbeeUart::sendCommand(const char* cmd, int duration) {
    if (!validCommand(cmd)) {
        error("[ZIGBEE] Commande inconnue refusée : %s", cmd ? cmd : "(null)");
        return false;
    }
    if (duration >= 0 && (strcmp(cmd, "permit_join") != 0 || duration > 254)) {
        error("[ZIGBEE] Durée refusée pour '%s'.", cmd);
        return false;
    }
    if (!_initialized || !_cfg.useZigbee()) {
        error("[ZIGBEE] Impossible d'envoyer '%s' : UART1 non initialisé.", cmd);
        return false;
    }

    char frame[64];
    const int n = duration >= 0
        ? snprintf(frame, sizeof(frame), "{\"cmd\":\"%s\",\"duration\":%d}\n", cmd, duration)
        : snprintf(frame, sizeof(frame), "{\"cmd\":\"%s\"}\n", cmd);
    if (n <= 0 || static_cast<size_t>(n) >= sizeof(frame)) return false;

    if (Serial1.availableForWrite() < n) {
        error("[ZIGBEE] FIFO TX UART1 saturée, commande '%s' ignorée.", cmd);
        return false;
    }

    const size_t written = Serial1.write(reinterpret_cast<const uint8_t*>(frame), static_cast<size_t>(n));
    if (written != static_cast<size_t>(n)) {
        error("[ZIGBEE] Écriture UART1 incomplète pour '%s'.", cmd);
        return false;
    }

    copyBounded(_lastCommand, sizeof(_lastCommand), cmd);
    _lastCommandMs = millis();
    if (_lastCommandMs == 0) _lastCommandMs = 1;
    ++_txCmdCount;

    frame[n - 1] = '\0';
    info("[ZIGBEE] Commande envoyée vers H2 (TX=GPIO%u) : %s", actualTxPin(), frame);
    return true;
}

// ---------------------------------------------------------------------------
// Parseur de lignes H2 -> Heltec
// ---------------------------------------------------------------------------

void ZigbeeUart::processLine(const char* rawLine, size_t len, uint32_t nowMs) {
    if (!rawLine) return;
    size_t start = 0;
    while (start < len && (rawLine[start] == ' ' || rawLine[start] == '\t')) {
        ++start;
    }
    size_t end = len;
    while (end > start && (rawLine[end - 1] == ' ' || rawLine[end - 1] == '\t')) {
        --end;
    }
    if (end <= start) return;

    const char* trimmed = rawLine + start;
    const size_t trimmedLen = end - start;

    // Les logs de démarrage non-JSON du H2 sont ignorés rapidement sans bloquer.
    if (trimmed[0] != '{' || trimmed[trimmedLen - 1] != '}') {
        ++_ignoredLines;
        return;
    }

    JsonDocument doc;
    const DeserializationError err = deserializeJson(doc, trimmed, trimmedLen);
    if (err || !doc.is<JsonObjectConst>()) {
        ++_ignoredLines;
        return;
    }

    const uint32_t stamp = nowMs ? nowMs : 1;
    JsonObjectConst obj = doc.as<JsonObjectConst>();

    // Identification par clé (une mesure peut s'intercaler entre une commande et sa réponse).
    if (obj["device"].is<JsonObjectConst>()) {
        handleDeviceInfo(obj["device"].as<JsonObjectConst>(), stamp);
    } else if (obj["event"].is<const char*>()) {
        handleEvent(obj, stamp);
    } else if (!obj["temp"].isNull() || !obj["hum"].isNull() || !obj["press"].isNull()
               || !obj["batt"].isNull() || !obj["volt"].isNull()) {
        handleMeasurement(obj, stamp);
    } else if (!obj["status"].isNull() || !obj["error"].isNull()) {
        handleStatus(obj, stamp);
    } else {
        ++_ignoredLines;
    }
}

void ZigbeeUart::handleMeasurement(JsonObjectConst obj, uint32_t nowMs) {
    ZigbeeDevice* d = upsertDevice(obj["ieee"].as<const char*>(), obj["src"].as<const char*>(), nowMs);
    if (!d) return;
    if (obj["ep"].is<long>() && !obj["ep"].is<bool>()) {
        const long ep = obj["ep"].as<long>();
        if (ep > 0 && ep < 241) d->ep = static_cast<uint8_t>(ep);
    }

    bool invalid = false;
    bool accepted = false;
    float v = NAN;

    if (!obj["temp"].isNull()) {
        JsonVariantConst unitVar = obj["unit"];
        bool unitOk = unitVar.isNull();
        if (!unitOk && unitVar.is<const char*>()) {
            const char* u = unitVar.as<const char*>();
            unitOk = strcmp(u, "C") == 0 || strcmp(u, "c") == 0
                || strcmp(u, "°C") == 0 || strcmp(u, "degC") == 0;
        }
        if (jsonNumber(obj["temp"], v) && unitOk && v >= kMinTempC && v <= kMaxTempC) {
            d->temp = v;
            d->lastTempMs = nowMs;
            d->metrics |= ZigbeeDevice::TEMP;
            _lastTemperature = v;
            _lastTempMs = nowMs;
            _tempExpired = false;
            _hasNewTemperature = true;
            ++_rxTempCount;
            accepted = true;
            debug("[ZIGBEE] Température %s : %.2f °C", d->key, v);
        } else {
            invalid = true;
        }
    }
    if (!obj["hum"].isNull()) {
        if (jsonNumber(obj["hum"], v) && v >= 0.0f && v <= 100.0f) {
            d->hum = v;
            d->metrics |= ZigbeeDevice::HUM;
            accepted = true;
        } else {
            invalid = true;
        }
    }
    if (!obj["press"].isNull()) {
        if (jsonNumber(obj["press"], v) && v >= 300.0f && v <= 1200.0f) {
            d->press = v;
            d->metrics |= ZigbeeDevice::PRESS;
            accepted = true;
        } else {
            invalid = true;
        }
    }
    if (!obj["batt"].isNull()) {
        if (jsonNumber(obj["batt"], v) && v >= 0.0f && v <= 100.0f) {
            d->batt = static_cast<int16_t>(std::lround(v));
            d->metrics |= ZigbeeDevice::BATT;
            accepted = true;
        } else {
            invalid = true;
        }
    }
    if (!obj["volt"].isNull()) {
        if (jsonNumber(obj["volt"], v) && v >= 0.0f && v <= 10000.0f) {
            d->volt = static_cast<int32_t>(std::lround(v));
            d->metrics |= ZigbeeDevice::VOLT;
            accepted = true;
        } else {
            invalid = true;
        }
    }

    if (accepted) {
        ++_rxMeasureCount;
        d->lastSeenMs = nowMs;
        d->online = true;
        d->mqttDirty = true;
    }
    if (invalid) {
        ++_invalidTempCount;
        if (_lastInvalidWarnMs == 0 || (nowMs - _lastInvalidWarnMs) >= 60000UL) {
            _lastInvalidWarnMs = nowMs;
            warning(String("[ZIGBEE] Mesure invalide ou hors limites ignorée (sonde ") + d->key + ").");
        }
    }
}

void ZigbeeUart::handleEvent(JsonObjectConst obj, uint32_t nowMs) {
    ++_rxEventCount;
    const char* event = obj["event"].as<const char*>();
    const char* ieee = obj["ieee"].as<const char*>();
    const char* src = obj["src"].as<const char*>();

    if (strcmp(event, "device_left") == 0) {
        ZigbeeDevice* d = validIeee(ieee) ? findMutable(ieee) : (src ? findMutable(src) : nullptr);
        if (d) {
            d->online = false;
            d->mqttDirty = true;
        }
        info("[ZIGBEE] Sonde %s (%s) a quitté le réseau.", ieee ? ieee : "?", src ? src : "?");
        return;
    }
    if (strcmp(event, "device_joined") != 0 && strcmp(event, "device_ready") != 0) {
        ++_ignoredLines;
        return;
    }

    ZigbeeDevice* d = upsertDevice(ieee, src, nowMs);
    if (!d) return;
    d->lastSeenMs = nowMs;
    d->online = true;
    d->mqttDirty = true;
    if (strcmp(event, "device_ready") == 0) {
        d->ready = true;
        const char* model = obj["model"].as<const char*>();
        if (model && model[0] && strcmp(model, d->model) != 0) {
            copyBounded(d->model, sizeof(d->model), model);
            d->discovered = 0;
        }
        info("[ZIGBEE] Sonde %s prête (%s).", d->key, d->model[0] ? d->model : "modèle inconnu");
    } else {
        info("[ZIGBEE] Sonde %s (%s) a rejoint le réseau.", d->key, d->src);
    }
}

void ZigbeeUart::handleDeviceInfo(JsonObjectConst dev, uint32_t nowMs) {
    const char* ieee = dev["ieee"].as<const char*>();
    const char* src = dev["src"].as<const char*>();
    if (!validIeee(ieee) && !validShortAddr(src)) {
        ++_ignoredLines;
        return;
    }
    ZigbeeDevice* d = upsertDevice(ieee, src, nowMs);
    if (!d) return;

    if (dev["ep"].is<long>() && !dev["ep"].is<bool>()) {
        const long ep = dev["ep"].as<long>();
        if (ep > 0 && ep < 241) d->ep = static_cast<uint8_t>(ep);
    }
    const char* manuf = dev["manuf"].as<const char*>();
    if (manuf && manuf[0] && strcmp(manuf, d->manuf) != 0) {
        copyBounded(d->manuf, sizeof(d->manuf), manuf);
        d->discovered = 0;
    }
    const char* model = dev["model"].as<const char*>();
    if (model && model[0] && strcmp(model, d->model) != 0) {
        copyBounded(d->model, sizeof(d->model), model);
        d->discovered = 0;
    }
    if (dev["ready"].is<bool>()) d->ready = dev["ready"].as<bool>();

    // last_seen est relatif à l'horloge de l'H2 : n'antidater que si rien n'a été reçu localement.
    if (d->lastSeenMs == 0 && dev["last_seen"].is<long>() && !dev["last_seen"].is<bool>()) {
        const long lastSeenSec = dev["last_seen"].as<long>();
        if (lastSeenSec >= 0 && static_cast<uint32_t>(lastSeenSec) < timeoutMs() / 1000UL) {
            const uint32_t stamp = nowMs - static_cast<uint32_t>(lastSeenSec) * 1000UL;
            d->lastSeenMs = stamp ? stamp : 1;
            d->online = true;
        }
    }
    d->mqttDirty = true;
}

void ZigbeeUart::handleStatus(JsonObjectConst obj, uint32_t nowMs) {
    if (obj["status"].is<const char*>() && strcmp(obj["status"].as<const char*>(), "devices_end") == 0) {
        _lastDevicesCount = obj["count"].is<long>() ? static_cast<int32_t>(obj["count"].as<long>()) : -1;
        info("[ZIGBEE] Liste des sondes H2 reçue (%ld appareil(s)).", static_cast<long>(_lastDevicesCount));
        return;
    }

    serializeJson(obj, _lastStatus, sizeof(_lastStatus));
    _lastStatusMs = nowMs;
    ++_rxStatusCount;
    const bool recentCmd = _lastCommandMs != 0 && (nowMs - _lastCommandMs) <= 10000UL;
    if (recentCmd || _lastStatusLogMs == 0 || (nowMs - _lastStatusLogMs) >= 10000UL) {
        _lastStatusLogMs = nowMs;
        info("[ZIGBEE] Réponse H2 : %s", _lastStatus);
    }
    // Réponse à {"cmd":"status"} (porte "role") conservée en retain ; le reste en simple événement.
    publishCoordinatorStatus(_lastStatus, !obj["role"].isNull());
}

void ZigbeeUart::feedByte(char c, uint32_t nowMs) {
    if (c == '\n') {
        if (_lineOverflow) {
            _lineLen = 0;
            _lineOverflow = false;
            ++_overflowCount;
            return;
        }
        _lineBuf[_lineLen] = '\0';
        processLine(_lineBuf, _lineLen, nowMs);
        _lineLen = 0;
        return;
    }

    if (c == '\r' || c == '\0') {
        return;
    }

    if (_lineOverflow) {
        return;
    }

    // Ignorer les octets parasites non-ASCII en tout début de ligne (glitch de boot UART).
    if (_lineLen == 0 && (static_cast<uint8_t>(c) < 0x20 || static_cast<uint8_t>(c) >= 0x7F)) {
        return;
    }

    if (_lineLen < kMaxLineLen) {
        _lineBuf[_lineLen++] = c;
    } else {
        _lineOverflow = true;
        _lineLen = 0;
    }
}

void ZigbeeUart::checkExpiration(uint32_t nowMs) {
    const uint32_t timeout = timeoutMs();
    if (_lastTempMs != 0 && !_tempExpired && (nowMs - _lastTempMs) >= timeout) {
        _tempExpired = true;
        warning(String("[ZIGBEE] Aucune mesure reçue depuis ")
                + String(_cfg.zigbeeTimeoutSec()) + " s : mesure expirée.");
        if (_mqttReady) publishLegacyMqtt(false);
    }
    for (auto& d : _devices) {
        if (d.used && d.online && d.lastSeenMs != 0 && (nowMs - d.lastSeenMs) >= timeout) {
            d.online = false;
            d.mqttDirty = true;
            warning(String("[ZIGBEE] Sonde ") + d.key + " muette depuis "
                    + String(_cfg.zigbeeTimeoutSec()) + " s : hors ligne.");
        }
    }
    propagateZones(nowMs);
}

void ZigbeeUart::loop() {
    const uint32_t nowMs = millis();

    if (_initialized && _cfg.useZigbee()) {
        size_t budget = kMaxBytesPerLoop;
        while (budget > 0 && Serial1.available() > 0) {
            const int ch = Serial1.read();
            if (ch < 0) break;
            feedByte(static_cast<char>(ch), nowMs);
            --budget;
        }
    }

    checkExpiration(nowMs);

    if (!_cfg.useZigbee() || !_mqttReady) return;

    const bool mqttConnected = _mqtt.connected();
    if (mqttConnected && !_mqttWasConnected) {
        publishLegacyMqtt(hasValidTemperature(nowMs));
        markAllMqttDirty();  // republier discovery + états après (re)connexion
    }
    _mqttWasConnected = mqttConnected;

    if (_hasNewTemperature) {
        _hasNewTemperature = false;
        publishLegacyMqtt(true);
    }

    if (!mqttConnected) return;
    uint8_t published = 0;
    for (auto& d : _devices) {
        if (published >= kMaxMqttPublishPerLoop) break;
        if (d.used && d.mqttDirty) {
            publishDeviceMqtt(d);
            ++published;
        }
    }
}
