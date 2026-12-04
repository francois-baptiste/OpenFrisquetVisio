#include "ZigbeeUart.h"
#include <cstring>
#include <cmath>

#if defined(ESP32)
#include <driver/gpio.h>
#if defined(CONFIG_IDF_TARGET_ESP32S3)
#include "soc/usb_serial_jtag_reg.h"
#endif
#endif

ZigbeeUart::ZigbeeUart(Config& cfg, MqttManager& mqtt, Zone& z1, Zone& z2, Zone& z3)
    : _cfg(cfg), _mqtt(mqtt), _zone1(z1), _zone2(z2), _zone3(z3) {}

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
        || strcmp(cmd, "permit_join") == 0
        || strcmp(cmd, "factory_reset") == 0;
}

void ZigbeeUart::syncZonesConfig() {
    const bool active = _cfg.useZigbee();
    _zone1.setSondeZigbee(active && _cfg.useZone1() && _cfg.useZigbeeZone(1));
    _zone2.setSondeZigbee(active && _cfg.useZone2() && _cfg.useZigbeeZone(2));
    _zone3.setSondeZigbee(active && _cfg.useZone3() && _cfg.useZigbeeZone(3));

    if (hasValidTemperature(millis())) {
        propagateTemperature();
    }
}

void ZigbeeUart::begin() {
    syncZonesConfig();
    initMqtt();
    reconfigure();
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
        _mqtt.publishAvailability(_mqttEntities.temperature, hasValidTemperature(millis()));
    } else {
        _mqtt.removeEntityDiscovery(*device, _mqttEntities.temperature);
        _mqtt.removeEntityDiscovery(*device, _mqttEntities.permitJoin);
        _mqtt.removeEntityDiscovery(*device, _mqttEntities.statusBtn);
    }
    _mqttReady = true;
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
        if (_mqttReady) publishMqtt(false);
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

    Serial1.setRxBufferSize(512);
    Serial1.begin(kBaudRate, SERIAL_8N1, static_cast<int8_t>(rxPin), static_cast<int8_t>(txPin));
    _initialized = true;

    info("[ZIGBEE] UART1 prêt à %lu bauds (RX=GPIO%u, TX=GPIO%u%s, expiration=%u s).",
         static_cast<unsigned long>(kBaudRate), rxPin, txPin,
         _cfg.zigbeeSwapPins() ? ", RX/TX inversés" : "",
         static_cast<unsigned>(_cfg.zigbeeTimeoutSec()));

    // Demande initiale non-bloquante : si le H2 est déjà démarré, son statut remonte aussitôt.
    sendCommand("status");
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

bool ZigbeeUart::sendCommand(const char* cmd) {
    if (!validCommand(cmd)) {
        error("[ZIGBEE] Commande inconnue refusée : %s", cmd ? cmd : "(null)");
        return false;
    }
    if (!_initialized || !_cfg.useZigbee()) {
        error("[ZIGBEE] Impossible d'envoyer '%s' : UART1 non initialisé.", cmd);
        return false;
    }

    char frame[40];
    const int n = snprintf(frame, sizeof(frame), "{\"cmd\":\"%s\"}\n", cmd);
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

    strncpy(_lastCommand, cmd, sizeof(_lastCommand) - 1);
    _lastCommand[sizeof(_lastCommand) - 1] = '\0';
    _lastCommandMs = millis();
    if (_lastCommandMs == 0) _lastCommandMs = 1;
    ++_txCmdCount;

    info("[ZIGBEE] Commande envoyée vers H2 (TX=GPIO%u) : {\"cmd\":\"%s\"}", actualTxPin(), cmd);
    return true;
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

void ZigbeeUart::processLine(const char* rawLine, size_t len, uint32_t nowMs) {
    if (!rawLine || len == 0) return;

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
    bool sawTempKey = false;
    bool hasOtherKeys = false;
    for (JsonPairConst kv : obj) {
        const char* key = kv.key().c_str();
        if (strcmp(key, "temp") == 0) {
            sawTempKey = true;
        } else if (strcmp(key, "unit") != 0 && strcmp(key, "src") != 0 && strcmp(key, "ep") != 0) {
            // "src"/"ep" accompagnent "temp" quand CONFIG_APP_JSON_INCLUDE_SOURCE=y côté H2.
            hasOtherKeys = true;
        }
    }

    if (sawTempKey) {
        JsonVariantConst tempVar = obj["temp"];
        const bool numericOk = !tempVar.isNull() && !tempVar.is<bool>()
            && (tempVar.is<float>() || tempVar.is<double>() || tempVar.is<long>());

        JsonVariantConst unitVar = obj["unit"];
        bool unitOk = unitVar.isNull();
        if (!unitOk && unitVar.is<const char*>()) {
            const char* u = unitVar.as<const char*>();
            unitOk = strcmp(u, "C") == 0 || strcmp(u, "c") == 0
                || strcmp(u, "°C") == 0 || strcmp(u, "degC") == 0;
        }

        const float value = numericOk ? tempVar.as<float>() : NAN;
        if (numericOk && unitOk && std::isfinite(value) && value >= kMinTempC && value <= kMaxTempC) {
            _lastTemperature = value;
            _lastTempMs = stamp;
            _tempExpired = false;
            _hasNewTemperature = true;
            ++_rxTempCount;
            debug("[ZIGBEE] Température reçue : %.2f °C", value);
        } else {
            ++_invalidTempCount;
            if (_lastInvalidWarnMs == 0 || (stamp - _lastInvalidWarnMs) >= 60000UL) {
                _lastInvalidWarnMs = stamp;
                warning(String("[ZIGBEE] Trame 'temp' invalide ou hors limites (-30..+60 °C) ignorée."));
            }
        }
    }

    if (!sawTempKey || hasOtherKeys) {
        serializeJson(obj, _lastStatus, sizeof(_lastStatus));
        _lastStatusMs = stamp;
        ++_rxStatusCount;
        const bool recentCmd = _lastCommandMs != 0 && (stamp - _lastCommandMs) <= 10000UL;
        if (recentCmd || _lastStatusLogMs == 0 || (stamp - _lastStatusLogMs) >= 10000UL) {
            _lastStatusLogMs = stamp;
            info("[ZIGBEE] Réponse H2 : %s", _lastStatus);
        }
    }
}

void ZigbeeUart::checkExpiration(uint32_t nowMs) {
    if (_lastTempMs == 0 || _tempExpired) return;
    const uint32_t timeoutMs = static_cast<uint32_t>(_cfg.zigbeeTimeoutSec()) * 1000UL;
    if ((nowMs - _lastTempMs) >= timeoutMs) {
        _tempExpired = true;
        warning(String("[ZIGBEE] Aucune mesure reçue depuis ")
                + String(_cfg.zigbeeTimeoutSec()) + " s : mesure expirée.");
        expireZones();
        if (_mqttReady) publishMqtt(false);
    }
}

void ZigbeeUart::propagateTemperature() {
    if (!_cfg.useZigbee() || std::isnan(_lastTemperature) || _tempExpired) return;
    if (_cfg.useZone1() && _cfg.useZigbeeZone(1)) _zone1.actualiserAmbianteZigbee(_lastTemperature);
    if (_cfg.useZone2() && _cfg.useZigbeeZone(2)) _zone2.actualiserAmbianteZigbee(_lastTemperature);
    if (_cfg.useZone3() && _cfg.useZigbeeZone(3)) _zone3.actualiserAmbianteZigbee(_lastTemperature);
}

void ZigbeeUart::expireZones() {
    if (_cfg.useZone1() && _cfg.useZigbeeZone(1)) _zone1.expirerAmbianteZigbee();
    if (_cfg.useZone2() && _cfg.useZigbeeZone(2)) _zone2.expirerAmbianteZigbee();
    if (_cfg.useZone3() && _cfg.useZigbeeZone(3)) _zone3.expirerAmbianteZigbee();
}

void ZigbeeUart::publishMqtt(bool available) {
    if (!_mqttReady || !_cfg.useZigbee()) return;
    _mqtt.publishAvailability(_mqttEntities.temperature, available);
    if (available && !std::isnan(_lastTemperature)) {
        _mqtt.publishState(_mqttEntities.temperature, std::round(_lastTemperature * 10.0f) / 10.0f, 1);
    }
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

    const bool mqttConnected = _mqtt.connected();
    if (mqttConnected && !_mqttWasConnected && _cfg.useZigbee()) {
        publishMqtt(hasValidTemperature(nowMs));
    }
    _mqttWasConnected = mqttConnected;

    if (_hasNewTemperature) {
        _hasNewTemperature = false;
        propagateTemperature();
        publishMqtt(true);
    }
}
