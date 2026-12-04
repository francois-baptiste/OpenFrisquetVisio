#pragma once

#include <Board.h>
#include <ArduinoJson.h>
#include <cmath>
#include "Config.h"
#include "Logs.h"
#include "MQTT/MqttManager.h"
#include "Frisquet/Zone.h"

// Sonde connue du coordinateur ESP32-H2 (registre RAM, alias persistés en NVS).
struct ZigbeeDevice {
    enum Metric : uint8_t {
        TEMP = 1,
        HUM = 2,
        PRESS = 4,
        BATT = 8,
        VOLT = 16,
    };

    bool used = false;
    bool hasIeee = false;       // clé = IEEE 16 hex (sinon "0xNNNN" ou "default")
    char key[17] = {};
    char src[8] = {};
    uint8_t ep = 0;
    char model[33] = {};
    char manuf[33] = {};
    char alias[33] = {};
    float temp = NAN;
    float hum = NAN;
    float press = NAN;
    int16_t batt = -1;
    int32_t volt = -1;
    uint32_t lastTempMs = 0;
    uint32_t lastSeenMs = 0;
    uint8_t metrics = 0;        // métriques déjà reçues
    uint8_t discovered = 0;     // discovery Home Assistant publiée (par métrique)
    bool ready = false;         // interview H2 terminée (réponse "devices")
    bool online = false;
    bool mqttDirty = false;     // état/discovery à publier

    // Nom affiché : alias, sinon modèle, sinon clé.
    const char* displayName() const { return alias[0] ? alias : model[0] ? model : key; }
};

class ZigbeeUart {
public:
    static constexpr uint32_t kBaudRate = 115200;
    static constexpr float kMinTempC = -30.0f;
    static constexpr float kMaxTempC = 60.0f;
    static constexpr uint16_t kMinTimeoutSec = 60;
    static constexpr uint16_t kMaxTimeoutSec = 7200;
    static constexpr uint16_t kDefaultTimeoutSec = 900;
    static constexpr size_t kMaxLineLen = 511;
    static constexpr size_t kMaxBytesPerLoop = 512;
    static constexpr size_t kRxBufferSize = 4096;   // rafale "devices" : 12 lignes x 255 octets
    static constexpr size_t kMaxDevices = 12;
    static constexpr size_t kMaxAliasLen = 32;
    static constexpr uint8_t kMaxFusionSensors = 6;
    static constexpr uint8_t kMaxMqttPublishPerLoop = 2;

    ZigbeeUart(Config& cfg, MqttManager& mqtt, Zone& z1, Zone& z2, Zone& z3);

    static bool validPins(uint8_t rxPin, uint8_t txPin, bool ds18b20Active = false);
    static bool validCommand(const char* cmd);
    // Clé de sonde acceptée pour l'affectation d'une zone.
    static bool validSensorKey(const char* key);
    // Source ambiante d'une zone : "auto", une clé de sonde, ou une fusion
    // "min:<clé>,<clé>[,...]" / "max:..." / "avg:..." (2 à kMaxFusionSensors sondes distinctes).
    static bool validZoneSource(const char* source);
    static bool validIeee(const char* ieee);

    void syncZonesConfig();
    void begin();
    void loop();
    bool reconfigure();

    // duration >= 0 uniquement pour permit_join (0..254 s, 0 ferme le réseau).
    bool sendCommand(const char* cmd, int duration = -1);
    bool swapPinsAndRestart();
    // Alias vide = suppression. Persisté en NVS (écriture uniquement sur action utilisateur).
    bool setAlias(const char* key, const char* alias);

    // Parseur non-bloquant (exposé aussi pour les tests unitaires natifs)
    void feedByte(char c, uint32_t nowMs);
    void processLine(const char* rawLine, size_t len, uint32_t nowMs);
    void checkExpiration(uint32_t nowMs);

    bool isEnabled() const { return _cfg.useZigbee(); }
    bool isInitialized() const { return _initialized; }
    uint8_t actualRxPin() const { return _cfg.zigbeeActualRxPin(); }
    uint8_t actualTxPin() const { return _cfg.zigbeeActualTxPin(); }

    // Dernière température reçue toutes sondes confondues (mode "auto", rétrocompatible).
    bool hasValidTemperature(uint32_t nowMs) const {
        if (_lastTempMs == 0 || _tempExpired || std::isnan(_lastTemperature)) return false;
        return (nowMs - _lastTempMs) < timeoutMs();
    }
    bool isExpired() const { return _tempExpired; }
    float currentTemperature(uint32_t nowMs) const {
        return hasValidTemperature(nowMs) ? _lastTemperature : NAN;
    }
    float lastRawTemperature() const { return _lastTemperature; }
    uint32_t lastTempMs() const { return _lastTempMs; }
    int32_t tempAgeSec(uint32_t nowMs) const {
        return _lastTempMs ? static_cast<int32_t>((nowMs - _lastTempMs) / 1000UL) : -1;
    }

    // Température valide de la source affectée à une zone ("auto", clé de sonde ou fusion).
    float sensorTemperature(const char* source, uint32_t nowMs) const;
    // Nombre de sondes de la source actuellement valides (0 si aucune mesure exploitable).
    uint8_t zoneSourceValidCount(const char* source, uint32_t nowMs) const;

    size_t deviceCount() const;
    const ZigbeeDevice* deviceAt(size_t index) const;   // index sur les entrées utilisées
    const ZigbeeDevice* findDevice(const char* key) const;
    static int32_t ageSec(uint32_t stampMs, uint32_t nowMs) {
        return stampMs ? static_cast<int32_t>((nowMs - stampMs) / 1000UL) : -1;
    }

    // Charges utiles MQTT (publiques pour les tests natifs).
    String mqttBaseTopic() const;
    String deviceTopic(const ZigbeeDevice& d, const char* leaf) const;
    static const char* metricName(uint8_t metric);
    static String discoveryTopic(const ZigbeeDevice& d, uint8_t metric);
    String buildStateJson(const ZigbeeDevice& d) const;
    String buildDiscoveryJson(const ZigbeeDevice& d, uint8_t metric) const;
    // Payload reçu sur <prefix>/zigbee/cmd : "status", "devices", "permit_join" ou JSON {"cmd":…,"duration":N}.
    bool handleMqttCommand(const String& payload);

    const char* lastStatus() const { return _lastStatus; }
    uint32_t lastStatusMs() const { return _lastStatusMs; }
    int32_t lastStatusAgeSec(uint32_t nowMs) const { return ageSec(_lastStatusMs, nowMs); }
    int32_t lastDevicesCount() const { return _lastDevicesCount; }

    const char* lastCommand() const { return _lastCommand; }
    uint32_t lastCommandMs() const { return _lastCommandMs; }
    int32_t lastCommandAgeSec(uint32_t nowMs) const { return ageSec(_lastCommandMs, nowMs); }

    uint32_t rxTempCount() const { return _rxTempCount; }
    uint32_t rxMeasureCount() const { return _rxMeasureCount; }
    uint32_t rxStatusCount() const { return _rxStatusCount; }
    uint32_t rxEventCount() const { return _rxEventCount; }
    uint32_t ignoredLines() const { return _ignoredLines; }
    uint32_t invalidTempCount() const { return _invalidTempCount; }
    uint32_t overflowCount() const { return _overflowCount; }
    uint32_t txCmdCount() const { return _txCmdCount; }
    uint32_t evictedCount() const { return _evictedCount; }

private:
    uint32_t timeoutMs() const { return static_cast<uint32_t>(_cfg.zigbeeTimeoutSec()) * 1000UL; }
    bool sensorValid(const ZigbeeDevice& d, uint32_t nowMs) const {
        return d.lastTempMs != 0 && !std::isnan(d.temp) && (nowMs - d.lastTempMs) < timeoutMs();
    }

    void initMqtt();
    void publishLegacyMqtt(bool available);
    void publishDeviceMqtt(ZigbeeDevice& d);
    void publishDeviceAvailability(const ZigbeeDevice& d);
    void publishCoordinatorStatus(const char* json, bool retain);
    void markAllMqttDirty();
    void propagateZones(uint32_t nowMs);
    // Évalue une source de zone ; mask = sondes valides retenues (bit i = i-ème sonde de la fusion).
    bool evaluateZoneSource(const char* source, uint32_t nowMs, float& temperature, uint32_t& stamp,
                            uint8_t& mask) const;
    bool sensorUsedByZone(const char* key) const;
    void loadAlias(ZigbeeDevice& d) const;

    ZigbeeDevice* findMutable(const char* key);
    ZigbeeDevice* upsertDevice(const char* ieee, const char* src, uint32_t nowMs);

    void handleMeasurement(JsonObjectConst obj, uint32_t nowMs);
    void handleEvent(JsonObjectConst obj, uint32_t nowMs);
    void handleDeviceInfo(JsonObjectConst dev, uint32_t nowMs);
    void handleStatus(JsonObjectConst obj, uint32_t nowMs);

    Config& _cfg;
    MqttManager& _mqtt;
    Zone* _zones[3];

    bool _initialized = false;
    bool _mqttReady = false;
    bool _mqttWasConnected = false;

    char _lineBuf[kMaxLineLen + 1] = {};
    size_t _lineLen = 0;
    bool _lineOverflow = false;

    ZigbeeDevice _devices[kMaxDevices];

    float _lastTemperature = NAN;
    uint32_t _lastTempMs = 0;
    bool _tempExpired = false;
    bool _hasNewTemperature = false;

    // Horodatage de la mesure appliquée à chaque zone (évite de rafraîchir l'âge sans nouvelle mesure).
    uint32_t _zoneTempStamp[3] = {0, 0, 0};
    bool _zoneExpired[3] = {false, false, false};
    uint8_t _zoneMask[3] = {0, 0, 0};

    char _lastStatus[256] = {};
    uint32_t _lastStatusMs = 0;
    int32_t _lastDevicesCount = -1;
    char _lastCommand[24] = {};
    uint32_t _lastCommandMs = 0;

    uint32_t _lastInvalidWarnMs = 0;
    uint32_t _lastStatusLogMs = 0;

    uint32_t _rxTempCount = 0;
    uint32_t _rxMeasureCount = 0;
    uint32_t _rxStatusCount = 0;
    uint32_t _rxEventCount = 0;
    uint32_t _ignoredLines = 0;
    uint32_t _invalidTempCount = 0;
    uint32_t _overflowCount = 0;
    uint32_t _txCmdCount = 0;
    uint32_t _evictedCount = 0;

    struct {
        MqttEntity temperature;
        MqttEntity permitJoin;
        MqttEntity statusBtn;
    } _mqttEntities;
};
