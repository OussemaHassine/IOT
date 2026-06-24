#include <WiFi.h>
#include <PubSubClient.h>
#include <DHT.h>
#include <ESPmDNS.h>   // resolve the broker by name instead of a hardcoded IP

#define DHTPIN 5
#define DHTTYPE DHT11
DHT dht(DHTPIN, DHTTYPE);

#define LED_GREEN  18
#define LED_YELLOW 19
#define LED_RED    21

// WiFi and MQTT settings
const char* ssid        = "Ouss";       // WiFi SSID (iPhone hotspot)
const char* password    = "jjjjjjjj";   // WiFi password
// Resolve the broker by its mDNS (.local) name so the firmware survives the Mac
// getting a new DHCP address on the hotspot, with no re-flash needed.
const char* mqtt_host   = "Oussemas-MacBook-Pro";  // the Mac's .local name; change if you rename it
const int   mqtt_port   = 1883;

WiFiClient espClient;
PubSubClient client(espClient);

// broker IP, filled in by mDNS before the first connect
IPAddress brokerIP;
bool brokerResolved = false;

// queue shared between the sensor and network tasks
QueueHandle_t tempQueue;
float lastSentTemp = 0.0;
const float TEMP_THRESHOLD = 0.5;

// LED thresholds (tuned for a ~27C room so all 3 colors are reachable)
const float TEMP_GREEN_MAX  = 30.0;  //        T < 30C  -> GREEN  (normal, room temp ~27 sits here)
const float TEMP_YELLOW_MAX = 33.0;  // 30 <= T < 33C  -> YELLOW (warning)
                                     // 33 <= T < 35C  -> RED solid (critical, not latched)
const float TEMP_CRITICAL   = 35.0;  //        T >= 35C  -> emergency interlock (latched, blinking red)
volatile bool emergencyTriggered = false;  // set once the interlock latches

// forward declarations
void SensorTask(void *parameter);
void NetworkTask(void *parameter);
void callback(char* topic, byte* payload, unsigned int length);
void setup_wifi();
bool resolveBroker();

void setup() {
  Serial.begin(115200);

  pinMode(LED_GREEN, OUTPUT);
  pinMode(LED_YELLOW, OUTPUT);
  pinMode(LED_RED, OUTPUT);

  digitalWrite(LED_GREEN, LOW);
  digitalWrite(LED_YELLOW, LOW);
  digitalWrite(LED_RED, LOW);

  dht.begin();
  setup_wifi();

  // start the mDNS responder so we can look up the broker by its .local name
  if (!MDNS.begin("esp32-mining-node")) {
    Serial.println("[mDNS] responder init failed");
  }
  resolveBroker();              // first try; NetworkTask keeps retrying if the Mac isn't up yet

  client.setCallback(callback); // handle incoming MQTT messages

  // queue holds readings waiting to be published
  tempQueue = xQueueCreate(5, sizeof(float));
  if (tempQueue == NULL) return;

  // start the two tasks
  xTaskCreate(SensorTask, "Sensor Task", 3000, NULL, 2, NULL);   // higher priority: local safety
  xTaskCreate(NetworkTask, "Network Task", 3000, NULL, 1, NULL); // lower priority: telemetry
}

void loop() {
  // empty: everything runs in the FreeRTOS tasks
}

void setup_wifi() {
  vTaskDelay(pdMS_TO_TICKS(10));
  Serial.print("\nConnecting to WiFi: ");
  Serial.println(ssid);

  WiFi.begin(ssid, password);
  while (WiFi.status() != WL_CONNECTED) {
    digitalWrite(LED_YELLOW, HIGH);
    vTaskDelay(pdMS_TO_TICKS(250));
    digitalWrite(LED_YELLOW, LOW);
    vTaskDelay(pdMS_TO_TICKS(250));
  }
  Serial.print("WiFi connected. IP: ");
  Serial.println(WiFi.localIP());
}

// Look up the broker's current IP from its mDNS hostname and point the MQTT
// client at it. Returns false (and leaves brokerResolved false) if the Mac
// isn't reachable yet, so the caller can retry.
bool resolveBroker() {
  Serial.print("[mDNS] resolving ");
  Serial.print(mqtt_host);
  Serial.println(".local ...");

  IPAddress ip = MDNS.queryHost(mqtt_host, 3000);  // 3s timeout
  // Reject "not found" (0.0.0.0) and loopback (127.x) answers; connecting to
  // 127.0.0.1 would point the ESP32 at itself. Retry until we get a real LAN IP.
  if (ip == IPAddress(0, 0, 0, 0) || ip[0] == 127) {
    Serial.println("[mDNS] no valid broker address yet, will retry");
    return false;
  }

  brokerIP = ip;
  brokerResolved = true;
  client.setServer(brokerIP, mqtt_port);
  Serial.print("[mDNS] broker resolved to ");
  Serial.println(brokerIP);
  return true;
}

// called by PubSubClient when a message arrives on a subscribed topic
void callback(char* topic, byte* payload, unsigned int length) {
  String inboundMessage = "";
  for (int i = 0; i < length; i++) { inboundMessage += (char)payload[i]; }

  if (inboundMessage == "PREDICTIVE_SHUTDOWN") {
    Serial.println("\nReceived shutdown override from gateway.");
    emergencyTriggered = true;
  }
}

void SensorTask(void *parameter) {
  while(1) {
    float currentTemp = dht.readTemperature();

    if (!isnan(currentTemp)) {
      Serial.print("Temp: ");
      Serial.print(currentTemp);
      Serial.println(" C");

      // hard local limit: latch the emergency if we hit the ceiling
      if (currentTemp >= TEMP_CRITICAL) {
        Serial.println("Critical temperature reached, latching local interlock.");
        emergencyTriggered = true;
      }

      // update the LEDs
      if (emergencyTriggered) {
        // latched: blink red (only clears on reset)
        digitalWrite(LED_GREEN, LOW);
        digitalWrite(LED_YELLOW, LOW);

        digitalWrite(LED_RED, HIGH); vTaskDelay(pdMS_TO_TICKS(100));
        digitalWrite(LED_RED, LOW);  vTaskDelay(pdMS_TO_TICKS(100));
        continue;
      }
      else if (currentTemp < TEMP_GREEN_MAX) {
        // green: normal
        digitalWrite(LED_GREEN, HIGH);
        digitalWrite(LED_YELLOW, LOW);
        digitalWrite(LED_RED, LOW);
      }
      else if (currentTemp < TEMP_YELLOW_MAX) {
        // yellow: warning
        digitalWrite(LED_GREEN, LOW);
        digitalWrite(LED_YELLOW, HIGH);
        digitalWrite(LED_RED, LOW);
      }
      else {
        // red solid: critical band (33-35C), not latched. If it climbs past
        // TEMP_CRITICAL the block above latches the blinking emergency.
        digitalWrite(LED_GREEN, LOW);
        digitalWrite(LED_YELLOW, LOW);
        digitalWrite(LED_RED, HIGH);
      }

      // only send a reading if it moved enough since the last one sent
      if (abs(currentTemp - lastSentTemp) >= TEMP_THRESHOLD) {
        xQueueSend(tempQueue, &currentTemp, portMAX_DELAY);
        lastSentTemp = currentTemp;
      }
    } else {
      Serial.println("Failed to read DHT11 on pin 5");
    }
    vTaskDelay(pdMS_TO_TICKS(5000));
  }
}

void NetworkTask(void *parameter) {
  float queuedMetricsBuffer;
  char mqttConvertContainer[10];

  while(1) {
    // make sure we know where the broker is before trying to connect
    if (!brokerResolved) {
      if (!resolveBroker()) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        continue;
      }
    }

    if (!client.connected()) {
      Serial.print("Connecting to broker... ");
      if (client.connect("ESP32_Mining_Node")) {
        Serial.println("ok");
        client.subscribe("mining/rig1/control/override"); // listen for shutdown override
      } else {
        Serial.println("failed, retrying");
      }
    }
    client.loop(); // keep the MQTT connection alive

    // publish any reading waiting in the queue (non-blocking)
    if (xQueueReceive(tempQueue, &queuedMetricsBuffer, pdMS_TO_TICKS(50)) == pdTRUE) {
      if (client.connected()) {
        dtostrf(queuedMetricsBuffer, 4, 2, mqttConvertContainer);
        client.publish("mining/rig1/metrics/temperature", mqttConvertContainer);
        Serial.print("Published: ");
        Serial.println(mqttConvertContainer);
      }
    }
    vTaskDelay(pdMS_TO_TICKS(50));
  }
}
