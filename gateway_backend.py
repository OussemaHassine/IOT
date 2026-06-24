import paho.mqtt.client as mqtt
import time
import numpy as np
from sklearn.ensemble import IsolationForest

# InfluxDB persistence is handled by Telegraf (see telegraf.conf), which
# subscribes to the same MQTT topic. This script only does anomaly detection
# and sends the shutdown override; it doesn't touch InfluxDB.
MQTT_BROKER = "172.20.10.4"  # set to the Mac's current hotspot IP (ipconfig getifaddr en0)

# last few (timestamp, temperature) readings, used to compute dT/dt
historical_vector_buffer = []

def on_connect(client, userdata, flags, rc):
    print("\nConnected to broker.")
    client.subscribe("mining/rig1/metrics/temperature")

def on_message(client, userdata, msg):
    try:
        timestamp_epoch = time.time()
        extracted_temp = float(msg.payload.decode())
        print(f"\nReceived: {extracted_temp:.2f} C")

        # keep the last 6 readings and work out the slope over that window
        historical_vector_buffer.append((timestamp_epoch, extracted_temp))
        if len(historical_vector_buffer) > 6:
            historical_vector_buffer.pop(0)

        if len(historical_vector_buffer) >= 2:
            delta_time = historical_vector_buffer[-1][0] - historical_vector_buffer[0][0]
            delta_temp = historical_vector_buffer[-1][1] - historical_vector_buffer[0][1]

            thermal_slope = delta_temp / delta_time if delta_time > 0 else 0.0
            print(f"   dT/dt = {thermal_slope:.4f} C/s")

            # A falling temperature is always safe, so only run the model on
            # warming trends. Treating anything <= 0 as fine means cooling can
            # never trigger a shutdown.
            if thermal_slope <= 0:
                print("   cooling or stable, ignoring")
            else:
                X_baseline_training = np.array([[0.001], [0.003], [0.005], [-0.001], [0.002], [0.000]])
                X_current_inference = np.array([[thermal_slope]])

                anomaly_model = IsolationForest(contamination=0.1, random_state=42)
                anomaly_model.fit(X_baseline_training)

                outlier_prediction = anomaly_model.predict(X_current_inference)

                # trip only if the warming slope is an outlier and faster than 0.04 C/s
                if outlier_prediction[0] == -1 and thermal_slope > 0.04:
                    print("Fast warming detected, sending shutdown override.")
                    client.publish("mining/rig1/control/override", "PREDICTIVE_SHUTDOWN")
                else:
                    print("   warming within normal range")

    except Exception as e:
        print(f"Error: {e}")

gateway_client = mqtt.Client()
gateway_client.on_connect = on_connect
gateway_client.on_message = on_message

gateway_client.connect(MQTT_BROKER, 1883, 60)
gateway_client.loop_forever()
