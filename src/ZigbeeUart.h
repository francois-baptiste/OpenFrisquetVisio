#pragma once

#include <Board.h>
#include <ArduinoJson.h>
#include <cmath>
#include "Config.h"
#include "Logs.h"
#include "MQTT/MqttManager.h"
#include "Frisquet/Zone.h"

class ZigbeeUart {
public:
    static constexpr uint32_t kBaudRate = 115200;
    static constexpr float kMinTempC = -30.0f;
    static constexpr float kMaxTempC = 60.0f;
    static constexpr uint16_t kMinTimeoutSec = 60;
    static constexpr uint16_t kMaxTimeoutSec = 7200;
    static constexpr uint16_t kDefaultTimeoutSec = 900;
    static constexpr size_t kMaxLineLen = 255;
    static constexpr size_t kMaxBytesPerLoop = 256;

    ZigbeeUart(Config& cfg, MqttManager& mqtt, Zone& z1, Zone& z2, Zone& z3);

    static bool validPins(uint8_t rxPin, uint8_t txPin, bool ds18b20Active = false);
    static bool validCommand(const char* cmd);

    void syncZonesConfig();
    void begin();
    void loop();
    bool reconfigure();

    bool sendCommand(const char* cmd);
    bool swapPinsAndRestart();

    // Parseur non-bloquant (exposé aussi pour les tests unitaires natifs)
    void feedByte(char c, uint32_t nowMs);
    void processLine(const char* rawLine, size_t len, uint32_t nowMs);
    void checkExpiration(uint32_t nowMs);

    bool isEnabled() const { return _cfg.useZigbee(); }
    bool isInitialized() const { return _initialized; }
    uint8_t actualRxPin() const { return _cfg.zigbeeActualRxPin(); }
    uint8_t actualTxPin() const { return _cfg.zigbeeActualTxPin(); }

    bool hasValidTemperature(uint32_t nowMs) const {
        if (_lastTempMs == 0 || _tempExpired || std::isnan(_lastTemperature)) return false;
        const uint32_t timeoutMs = static_cast<uint32_t>(_cfg.zigbeeTimeoutSec()) * 1000UL;
        return (nowMs - _lastTempMs) < timeoutMs;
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

    const char* lastStatus() const { return _lastStatus; }
    uint32_t lastStatusMs() const { return _lastStatusMs; }
    int32_t lastStatusAgeSec(uint32_t nowMs) const {
        return _lastStatusMs ? static_cast<int32_t>((nowMs - _lastStatusMs) / 1000UL) : -1;
    }

    const char* lastCommand() const { return _lastCommand; }
    uint32_t lastCommandMs() const { return _lastCommandMs; }
    int32_t lastCommandAgeSec(uint32_t nowMs) const {
        return _lastCommandMs ? static_cast<int32_t>((nowMs - _lastCommandMs) / 1000UL) : -1;
    }

    uint32_t rxTempCount() const { return _rxTempCount; }
    uint32_t rxStatusCount() const { return _rxStatusCount; }
    uint32_t ignoredLines() const { return _ignoredLines; }
    uint32_t invalidTempCount() const { return _invalidTempCount; }
    uint32_t overflowCount() const { return _overflowCount; }
    uint32_t txCmdCount() const { return _txCmdCount; }

private:
    void initMqtt();
    void publishMqtt(bool available);
    void propagateTemperature();
    void expireZones();

    Config& _cfg;
    MqttManager& _mqtt;
    Zone& _zone1;
    Zone& _zone2;
    Zone& _zone3;

    bool _initialized = false;
    bool _mqttReady = false;
    bool _mqttWasConnected = false;

    char _lineBuf[kMaxLineLen + 1] = {};
    size_t _lineLen = 0;
    bool _lineOverflow = false;

    float _lastTemperature = NAN;
    uint32_t _lastTempMs = 0;
    bool _tempExpired = false;
    bool _hasNewTemperature = false;

    char _lastStatus[256] = {};
    uint32_t _lastStatusMs = 0;
    char _lastCommand[24] = {};
    uint32_t _lastCommandMs = 0;

    uint32_t _lastInvalidWarnMs = 0;
    uint32_t _lastStatusLogMs = 0;

    uint32_t _rxTempCount = 0;
    uint32_t _rxStatusCount = 0;
    uint32_t _ignoredLines = 0;
    uint32_t _invalidTempCount = 0;
    uint32_t _overflowCount = 0;
    uint32_t _txCmdCount = 0;

    struct {
        MqttEntity temperature;
        MqttEntity permitJoin;
        MqttEntity statusBtn;
    } _mqttEntities;
};
