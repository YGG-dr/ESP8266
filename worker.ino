#include <Arduino.h>
#include <ArduinoJson.h>
#include <ESP8266WiFi.h>
#include <PubSubClient.h>

// =====================================================
// ESTADOS
// =====================================================

enum class State : uint8_t
{
    GREEN,
    YELLOW,
    RED,
    PURPLE
};

const char *stateName(State state)
{
    switch (state)
    {
    case State::GREEN:
        return "GREEN";

    case State::YELLOW:
        return "YELLOW";

    case State::RED:
        return "RED";

    case State::PURPLE:
        return "PURPLE";
    }

    return "UNKNOWN";
}

// =====================================================
// FLAGS
// =====================================================

constexpr uint8_t FLAG_PURPLE_MODE = 1 << 0;
constexpr uint8_t FLAG_OBSERVATION  = 1 << 1;
constexpr uint8_t FLAG_COOLDOWN     = 1 << 2;

// =====================================================
// LIMITES DE RUÍDO
// =====================================================

constexpr uint16_t YELLOW_ON  = 20;
constexpr uint16_t YELLOW_OFF = 15;

constexpr uint16_t RED_ON  = 80;
constexpr uint16_t RED_OFF = 70;

constexpr uint16_t PURPLE_ON = 180;

// =====================================================
// TEMPOS
// =====================================================

constexpr unsigned long WIFI_RECONNECT_INTERVAL = 5000;
constexpr unsigned long MQTT_RECONNECT_INTERVAL = 5000;

constexpr unsigned long PURPLE_DURATION     = 120000;
constexpr unsigned long OBSERVATION_DURATION = 300000;
constexpr unsigned long COOLDOWN_DURATION    = 2000;
constexpr unsigned long HEARTBEAT_INTERVAL   = 30000;

constexpr unsigned long SENSOR_WINDOW = 50;

// =====================================================
// WI-FI
// =====================================================

constexpr const char *WIFI_SSID = "MAT03 8995";
constexpr const char *WIFI_PASS = "12345678";

// =====================================================
// MQTT
// =====================================================

constexpr const char *MQTT_BROKER = "192.168.88.133";
constexpr uint16_t MQTT_PORT = 1883;

// =====================================================
// PINOS
// =====================================================

constexpr uint8_t PIN_MIC = A0;

constexpr uint8_t PIN_LED_R = 14; // D5
constexpr uint8_t PIN_LED_G = 12; // D6
constexpr uint8_t PIN_LED_B = 13; // D7

constexpr uint8_t PIN_BUZZER = 15; // D8

// =====================================================
// CORES
// =====================================================

struct Color
{
    uint16_t r;
    uint16_t g;
    uint16_t b;
};

constexpr Color COLOR_GREEN  = {0, 1023, 0};
constexpr Color COLOR_YELLOW = {1023, 1023, 0};
constexpr Color COLOR_RED    = {1023, 0, 0};
constexpr Color COLOR_PURPLE = {512, 0, 1023};

// =====================================================
// HARDWARE
// =====================================================

class Hardware
{
public:

    void init()
    {
        pinMode(PIN_MIC, INPUT);

        pinMode(PIN_LED_R, OUTPUT);
        pinMode(PIN_LED_G, OUTPUT);
        pinMode(PIN_LED_B, OUTPUT);

        pinMode(PIN_BUZZER, OUTPUT);

#ifdef ESP8266
        analogWriteRange(1023);
        analogWriteFreq(1000);
#endif

        setColor(COLOR_GREEN);
        setBuzzer(false);

        Serial.println("[HW] Hardware inicializado.");
    }

    uint16_t readMic()
    {
        return analogRead(PIN_MIC);
    }

    void setColor(const Color &color)
    {
        analogWrite(PIN_LED_R, color.r);
        analogWrite(PIN_LED_G, color.g);
        analogWrite(PIN_LED_B, color.b);
    }

    void setBuzzer(bool enabled)
    {
        analogWrite(PIN_BUZZER, enabled ? 512 : 0);
    }
};

// =====================================================
// OPERÁRIO
// =====================================================

class Operario
{
private:

    Hardware hw;

    State state = State::GREEN;
    uint8_t flags = 0;

    float filteredNoise = 0.0f;

    uint32_t dailyReds = 0;
    uint32_t dailyPurples = 0;

    unsigned long purpleStart = 0;
    unsigned long observationStart = 0;
    unsigned long cooldownStart = 0;
    unsigned long lastHeartbeat = 0;

    unsigned long lastWifiAttempt = 0;
    unsigned long lastMqttAttempt = 0;

    String clientId;
    String topicEvents;
    String topicStatus;
    String topicCommands;

    WiFiClient wifiClient;
    PubSubClient mqtt{wifiClient};

public:

    // =================================================
    // INIT
    // =================================================

    void init()
    {
        Serial.println("[APP] Inicializando Operario...");

        createIdentity();

        hw.init();

        setupWifi();

        mqtt.setServer(
            MQTT_BROKER,
            MQTT_PORT);

        mqtt.setCallback(
            [this](
                char *topic,
                byte *payload,
                unsigned int length)
            {
                handleMqttMessage(
                    topic,
                    payload,
                    length);
            });

        lastMqttAttempt =
            millis() - MQTT_RECONNECT_INTERVAL;

        Serial.println(
            "[APP] Operario inicializado.");
    }

    // =================================================
    // LOOP
    // =================================================

    void loop()
    {
        checkWifi();

        reconnectMqttIfNeeded();

        if (mqtt.connected())
            mqtt.loop();

        const uint16_t noise =
            readNoise();

        processNoise(noise);

        sendHeartbeat();

        delay(100);
    }

private:

    // =================================================
    // IDENTIDADE
    // =================================================

    void createIdentity()
    {
        String mac =
            WiFi.macAddress();

        mac.replace(
            ":",
            "");

        String id =
            mac.substring(
                mac.length() - 4);

        id.toUpperCase();

        clientId =
            "worker_" + id;

        topicEvents =
            "hive/events/" + clientId;

        topicStatus =
            "hive/status/" + clientId;

        topicCommands =
            "hive/cmds/" + clientId;

        Serial.printf(
            "[APP] Client ID: %s\n",
            clientId.c_str());
    }

    // =================================================
    // WI-FI
    // =================================================

    void setupWifi()
    {
        Serial.printf(
            "[WIFI] Conectando em %s...\n",
            WIFI_SSID);

        WiFi.mode(WIFI_STA);

        WiFi.setSleepMode(
            WIFI_NONE_SLEEP);

        WiFi.begin(
            WIFI_SSID,
            WIFI_PASS);

        const unsigned long start =
            millis();

        while (
            WiFi.status() != WL_CONNECTED)
        {
            delay(500);

            if (
                millis() - start >= 15000)
            {
                Serial.println(
                    "[WIFI] Timeout de conexão.");

                return;
            }
        }

        printWifiInfo();
    }

    void checkWifi()
    {
        if (
            WiFi.status() == WL_CONNECTED)
        {
            return;
        }

        const unsigned long now =
            millis();

        if (
            now - lastWifiAttempt <
            WIFI_RECONNECT_INTERVAL)
        {
            return;
        }

        lastWifiAttempt =
            now;

        Serial.println(
            "[WIFI] Conexão perdida. Reconectando...");

        WiFi.disconnect();

        WiFi.begin(
            WIFI_SSID,
            WIFI_PASS);
    }

    void printWifiInfo()
    {
        Serial.println(
            "[WIFI] Conectado.");

        Serial.printf(
            "[WIFI] IP: %s\n",
            WiFi.localIP()
                .toString()
                .c_str());

        Serial.printf(
            "[WIFI] Gateway: %s\n",
            WiFi.gatewayIP()
                .toString()
                .c_str());

        Serial.printf(
            "[WIFI] RSSI: %d dBm\n",
            WiFi.RSSI());
    }

    // =================================================
    // MQTT
    // =================================================

    void reconnectMqttIfNeeded()
    {
        if (
            WiFi.status() != WL_CONNECTED)
        {
            return;
        }

        if (
            mqtt.connected())
        {
            return;
        }

        const unsigned long now =
            millis();

        if (
            now - lastMqttAttempt <
            MQTT_RECONNECT_INTERVAL)
        {
            return;
        }

        lastMqttAttempt =
            now;

        connectMqtt();
    }

    void connectMqtt()
    {
        Serial.printf(
            "[MQTT] Conectando em %s:%u...\n",
            MQTT_BROKER,
            MQTT_PORT);

        JsonDocument lwt;

        lwt["id"] =
            clientId;

        lwt["state"] =
            "offline";

        String lwtPayload;

        serializeJson(
            lwt,
            lwtPayload);

        const bool connected =
            mqtt.connect(
                clientId.c_str(),
                nullptr,
                nullptr,
                topicStatus.c_str(),
                0,
                true,
                lwtPayload.c_str());

        if (!connected)
        {
            Serial.printf(
                "[MQTT] Falha. RC=%d\n",
                mqtt.state());

            return;
        }

        Serial.println(
            "[MQTT] Conectado.");

        if (
            !mqtt.subscribe(
                topicCommands.c_str()))
        {
            Serial.println(
                "[MQTT] Falha ao assinar comandos.");

            return;
        }

        Serial.printf(
            "[MQTT] Inscrito em %s\n",
            topicCommands.c_str());

        publishStatus("online");
    }

    void handleMqttMessage(
        char *topic,
        byte *payload,
        unsigned int length)
    {
        Serial.printf(
            "[MQTT RX] %s\n",
            topic);

        JsonDocument doc;

        const DeserializationError error =
            deserializeJson(
                doc,
                payload,
                length);

        if (error)
        {
            Serial.printf(
                "[MQTT RX] JSON inválido: %s\n",
                error.c_str());

            return;
        }

        const char *command =
            doc["cmd"];

        if (!command)
        {
            return;
        }

        if (
            strcmp(
                command,
                "reset_daily") == 0)
        {
            resetDailyCounters();
        }
    }

    void resetDailyCounters()
    {
        dailyReds = 0;
        dailyPurples = 0;

        Serial.println(
            "[APP] Contadores diários zerados.");

        publishEvent(
            "reset_counters");
    }

    // =================================================
    // MQTT EVENTS
    // =================================================

    void publishEvent(
        const char *event,
        const char *data = "")
    {
        if (
            !mqtt.connected())
        {
            return;
        }

        JsonDocument doc;

        doc["id"] =
            clientId;

        doc["event"] =
            event;

        doc["data"] =
            data;

        String payload;

        serializeJson(
            doc,
            payload);

        mqtt.publish(
            topicEvents.c_str(),
            payload.c_str());
    }

    void publishStatus(
        const char *customState = nullptr)
    {
        if (
            !mqtt.connected())
        {
            return;
        }

        const uint16_t noise =
            static_cast<uint16_t>(
                filteredNoise);

        JsonDocument doc;

        doc["id"] =
            clientId;

        doc["state"] =
            customState
                ? customState
                : stateName(state);

        doc["noise"] =
            noise;

        doc["noise_level"] =
            getNoiseLevel(noise);

        doc["uptime_s"] =
            millis() / 1000;

        String payload;

        serializeJson(
            doc,
            payload);

        mqtt.publish(
            topicStatus.c_str(),
            payload.c_str(),
            true);
    }

    // =================================================
    // SENSOR
    // =================================================

    uint16_t readNoise()
    {
        uint16_t minimum = 1023;
        uint16_t maximum = 0;

        uint32_t samples = 0;

        const unsigned long start =
            millis();

        while (
            millis() - start <
            SENSOR_WINDOW)
        {
            const uint16_t sample =
                hw.readMic();

            minimum =
                min(minimum, sample);

            maximum =
                max(maximum, sample);

            samples++;

            yield();
        }

        const uint16_t amplitude =
            maximum - minimum;

        filteredNoise =
            filteredNoise * 0.9f +
            amplitude * 0.1f;

        const uint16_t noise =
            static_cast<uint16_t>(
                filteredNoise);

        const char *level =
            getNoiseLevel(noise);

        // ---------------------------------------------
        // LEITURA DO MICROFONE
        // ---------------------------------------------

        Serial.printf(
            "[MIC] Samples: %lu | "
            "Min: %u | "
            "Max: %u | "
            "Amplitude: %u | "
            "Filtrado: %u | "
            "Nivel: %s\n",
            samples,
            minimum,
            maximum,
            amplitude,
            noise,
            level);

        return noise;
    }

    const char *getNoiseLevel(
        uint16_t noise)
    {
        if (
            noise >= PURPLE_ON)
        {
            return "MUITO_ALTO";
        }

        if (
            noise >= RED_ON)
        {
            return "ALTO";
        }

        if (
            noise >= YELLOW_ON)
        {
            return "MEDIO";
        }

        return "BAIXO";
    }

    // =================================================
    // ESTADOS
    // =================================================

    void setState(
        State newState)
    {
        if (
            newState == state)
        {
            return;
        }

        const State oldState =
            state;

        Serial.printf(
            "[STATE] %s -> %s\n",
            stateName(oldState),
            stateName(newState));

        applyStateHardware(
            newState);

        if (
            newState == State::RED)
        {
            dailyReds++;

            publishEvent(
                "entrou_vermelho");
        }

        if (
            newState == State::PURPLE)
        {
            enterPurpleMode();
        }

        if (
            oldState == State::RED &&
            newState != State::RED)
        {
            publishEvent(
                "saiu_vermelho");
        }

        state =
            newState;

        publishStatus();
    }

    void applyStateHardware(
        State newState)
    {
        switch (newState)
        {
        case State::GREEN:

            hw.setColor(
                COLOR_GREEN);

            hw.setBuzzer(false);

            break;

        case State::YELLOW:

            hw.setColor(
                COLOR_YELLOW);

            hw.setBuzzer(false);

            break;

        case State::RED:

            hw.setColor(
                COLOR_RED);

            hw.setBuzzer(false);

            break;

        case State::PURPLE:

            hw.setColor(
                COLOR_PURPLE);

            hw.setBuzzer(true);

            break;
        }
    }

    // =================================================
    // ROXO
    // =================================================

    void enterPurpleMode()
    {
        flags |=
            FLAG_PURPLE_MODE;

        purpleStart =
            millis();

        dailyPurples++;

        Serial.printf(
            "[APP] Modo ROXO ativado. Total: %lu\n",
            dailyPurples);

        publishEvent(
            "entrou_roxo");

        if (
            dailyPurples > 3)
        {
            publishEvent(
                "diretoria_acionada",
                "excesso_roxo_diario");
        }
    }

    void updatePurpleMode(
        unsigned long now)
    {
        if (
            !(flags & FLAG_PURPLE_MODE))
        {
            return;
        }

        if (
            now - purpleStart <
            PURPLE_DURATION)
        {
            return;
        }

        flags &=
            ~FLAG_PURPLE_MODE;

        flags |=
            FLAG_OBSERVATION;

        observationStart =
            now;

        hw.setBuzzer(false);

        state =
            State::GREEN;

        publishStatus();
    }

    // =================================================
    // OBSERVAÇÃO
    // =================================================

    bool updateObservation(
        uint16_t noise,
        unsigned long now)
    {
        if (
            !(flags & FLAG_OBSERVATION))
        {
            return false;
        }

        if (
            now - observationStart >=
            OBSERVATION_DURATION)
        {
            flags &=
                ~FLAG_OBSERVATION;

            setState(
                State::GREEN);

            return true;
        }

        if (
            noise >= PURPLE_ON)
        {
            publishEvent(
                "diretoria_acionada",
                "reincidencia_observacao");

            flags &=
                ~FLAG_OBSERVATION;

            flags |=
                FLAG_COOLDOWN;

            cooldownStart =
                now;
        }

        return true;
    }

    // =================================================
    // COOLDOWN
    // =================================================

    bool updateCooldown(
        unsigned long now)
    {
        if (
            !(flags & FLAG_COOLDOWN))
        {
            return false;
        }

        if (
            now - cooldownStart >=
            COOLDOWN_DURATION)
        {
            flags &=
                ~FLAG_COOLDOWN;

            return false;
        }

        return true;
    }

    // =================================================
    // PROCESSAMENTO
    // =================================================

    void processNoise(
        uint16_t noise)
    {
        const unsigned long now =
            millis();

        if (
            updateCooldown(now))
        {
            return;
        }

        updatePurpleMode(now);

        if (
            flags & FLAG_PURPLE_MODE)
        {
            return;
        }

        if (
            updateObservation(
                noise,
                now))
        {
            return;
        }

        processNormalState(
            noise);
    }

    void processNormalState(
        uint16_t noise)
    {
        State newState =
            state;

        if (
            noise >= PURPLE_ON)
        {
            newState =
                State::PURPLE;
        }
        else if (
            noise >= RED_ON)
        {
            newState =
                State::RED;
        }
        else if (
            state == State::RED &&
            noise < RED_OFF)
        {
            newState =
                noise >= YELLOW_ON
                    ? State::YELLOW
                    : State::GREEN;
        }
        else if (
            state == State::GREEN &&
            noise >= YELLOW_ON)
        {
            newState =
                State::YELLOW;
        }
        else if (
            state == State::YELLOW &&
            noise < YELLOW_OFF)
        {
            newState =
                State::GREEN;
        }

        setState(
            newState);
    }

    // =================================================
    // HEARTBEAT
    // =================================================

    void sendHeartbeat()
    {
        const unsigned long now =
            millis();

        if (
            now - lastHeartbeat <
            HEARTBEAT_INTERVAL)
        {
            return;
        }

        lastHeartbeat =
            now;

        publishStatus();
    }
};

// =====================================================
// INSTÂNCIA
// =====================================================

Operario app;

// =====================================================
// SETUP
// =====================================================

void setup()
{
    Serial.begin(9600);

    delay(100);

    Serial.println();
    Serial.println(
        "================================");

    Serial.println(
        "     HIVE WORKER ESP8266");

    Serial.println(
        "================================");

    app.init();

    Serial.println(
        "[APP] Sistema pronto.");
}

// =====================================================
// LOOP
// =====================================================

void loop()
{
    app.loop();
}
