import base64
import sys
import json
import time
import paho.mqtt.client as mqtt
from paho.mqtt.enums import CallbackAPIVersion

MQTT_ADDR = "127.0.0.1:13688"
MQTT_CLIENTID = "UWPClient_0"
MQTT_USERNAME = "UWPClient_User_0"
MQTT_PASSWORD = base64.b64decode(b'VVdQQ2xpZW50X1B3ZDg4ODg4MTc3MjY4OF8w').decode('utf-8')

MQTT_IGPU_ONLY_TOPIC = 'Setting/Control'
MQTT_STATUS_TOPIC = 'Setting/Status'

IGPU_ONLY_OFF_PAYLOAD = {
    "Action": "IGPU_ONLY_CONNECT_RB_OFF",
    "SetToWMIEC": "OK"
}
IGPU_ONLY_ON_PAYLOAD = {
    "Action": "IGPU_ONLY_CONNECT_RB_ON",
    "SetToWMIEC": "OK"
}
IGPU_ONLY_AUTO_PAYLOAD = {
    "Action": "IGPU_ONLY_CONNECT_RB_AUTO",
    "SetToWMIEC": "OK"
}

def print_help():
    print('机械革命 dGPU 开关控制')
    print("用法: python dgpu_ctrl.py [on|off|auto]")
    print("参数说明:")
    print("  on    : 切换到混合模式(核显省电模式-OFF)")
    print("  off   : 切换到仅集显模式(核显省电模式-ON)")
    print("  auto  : 自动模式")

def send_mqtt(payload, wait_status=False):
    client = mqtt.Client(client_id=MQTT_CLIENTID, callback_api_version=CallbackAPIVersion.VERSION2)
    client.username_pw_set(MQTT_USERNAME, MQTT_PASSWORD)
    host, port = MQTT_ADDR.split(":")
    port = int(port)
    status_result = None
    def on_message(client, userdata, msg):
        nonlocal status_result
        try:
            data = json.loads(msg.payload.decode())
            if "CheckDGpuStatusforIGpuOnlyOnSuccess" in data:
                status_result = data["CheckDGpuStatusforIGpuOnlyOnSuccess"]
        except Exception:
            pass
    try:
        client.connect(host, port, 60)
        if wait_status:
            client.subscribe(MQTT_STATUS_TOPIC)
            client.on_message = on_message
        client.loop_start()
        client.publish(MQTT_IGPU_ONLY_TOPIC, json.dumps(payload), qos=1).wait_for_publish(1.0)
        if wait_status:
            TIMEOUT = 20
            start = time.time()
            while status_result is None and time.time() - start < TIMEOUT:
                time.sleep(0.2)
            # print(f"{status_result=}, {time.time() - start=}")
            client.loop_stop()
            client.disconnect()
            return status_result
        client.loop_stop()
        client.disconnect()
        # print("已发送 MQTT 指令:", payload["Action"])
    except Exception as e:
        print("MQTT 连接或发送失败:", e)
    return None

def main():
    if len(sys.argv) < 2:
        print_help()
        return
    arg = sys.argv[1].lower()
    if arg == "on":
        send_mqtt(IGPU_ONLY_OFF_PAYLOAD)
    elif arg == "off":
        print(end='正在关闭 dGPU，请稍候...',flush=True)
        MAX_RETRY = 10
        retry_count = 0
        while True:
            status = send_mqtt(IGPU_ONLY_ON_PAYLOAD, wait_status=True)
            if status == 2:
                print()
                # print("dGPU 已彻底关闭！")
                break
            elif status == 1 or True:
                print(end='.', flush=True)
                send_mqtt(IGPU_ONLY_ON_PAYLOAD)
                retry_count += 1
                if retry_count >= MAX_RETRY:
                    print()
                    print(f"重试超过 {MAX_RETRY} 次，dGPU 关闭失败！")
                    break
                continue
    elif arg == "auto":
        send_mqtt(IGPU_ONLY_AUTO_PAYLOAD)
    else:
        print_help()

if __name__ == "__main__":
    main()
