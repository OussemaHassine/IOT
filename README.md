# IoT Thermal Monitoring for Computing Racks

A two-tier system that monitors the temperature of a computing rack (server cluster or mining rig) and reacts to overheating on two levels. An ESP32 reads the temperature, drives a traffic-light LED dashboard, and enforces a local hardware cutoff. A Python gateway watches the rate of temperature change and can remotely trip the node before it reaches the hard limit. The two halves communicate only over MQTT.

## How it works

- **Concurrency:** the ESP32 runs two FreeRTOS tasks, one for sensing and local safety (higher priority) and one for networking.
- **Bandwidth filter:** the node only publishes a reading once it has moved at least 0.5 C since the last one sent.
- **Anomaly detection:** the gateway computes dT/dt over a short window and runs an Isolation Forest on warming slopes. It sends a shutdown only when the slope is an outlier and faster than 0.04 C/s.
- **Two-layer fail-safe:** a local interlock latches at 35 C regardless of the network, and the gateway can also latch it remotely.

## Running it

Start the processes in this order:

1. `brew services start influxdb@2`
2. `mosquitto -c mosquitto.conf -v`
3. `export INFLUX_TOKEN=<your-token> && telegraf --config telegraf.conf`
4. `python3 gateway_backend.py`
5. Flash and power the ESP32 (`edge_firmware/edge_firmware.ino`).

Telegraf handles all InfluxDB persistence with no code; the Python gateway only does the anomaly detection and control.
