"""Read-only OTA MQTT metadata trace for field diagnosis."""

from __future__ import annotations

import argparse
import json
import sys
from datetime import datetime, timezone
from pathlib import Path

import paho.mqtt.client as mqtt

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "backend"))
from app import ota_protocol as ota  # noqa: E402
from app import v3_protocol as v3  # noqa: E402


def describe(topic: str, payload: bytes) -> dict[str, object] | None:
    if v3.looks_like_v3_frame(payload):
        frame = v3.decode_frame(payload)
        if frame.command in (v3.OTA_START, v3.OTA_CHUNK, v3.OTA_END):
            item: dict[str, object] = {
                "protocol": "V3", "command": hex(frame.command),
                "v3_sequence": frame.sequence, "bytes": len(payload),
            }
            if frame.command == v3.OTA_CHUNK:
                chunk = v3.decode_ota_chunk(frame.payload)
                item.update(transfer_id=chunk["transfer_id"],
                            block=chunk["packet_seq"], offset=chunk["offset"],
                            data_bytes=len(chunk["data"]))
            elif frame.command == v3.OTA_START:
                item["transfer_id"] = v3.decode_ota_start(frame.payload)["transfer_id"]
            return item
        if frame.command == v3.ACK:
            ack = v3.decode_ack(frame.payload)
            if ack["ack_type"] == 3:
                return {"protocol": "V3", "command": "OTA_ACK", **ack}
        return None
    if ota.looks_like_frame(payload):
        frame = ota.decode_frame(payload)
        item = {"protocol": "V1", "command": frame.type,
                "transfer_id": frame.transfer_id, "block": frame.seq,
                "offset": frame.offset, "bytes": len(payload)}
        if frame.type == int(ota.Cmd.ACK):
            ack = ota.decode_ack(frame.payload)
            item.update(result=ack.result_code, next_seq=ack.next_expected_seq,
                        committed=ack.committed_offset)
        return item
    return None


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--device", default="F407_1")
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=1883)
    args = parser.parse_args()
    client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2,
                         client_id=f"ota-trace-{args.device}")

    def on_connect(client: mqtt.Client, _userdata: object, _flags: object,
                   reason_code: object, _properties: object) -> None:
        if reason_code != 0:
            print(json.dumps({"event": "connect_error", "reason": str(reason_code)}), flush=True)
            return
        for suffix in ("down", "up", "ota/down", "ota/up"):
            client.subscribe(f"gateway/{args.device}/{suffix}", qos=1)
        print(json.dumps({"event": "subscribed", "device": args.device}), flush=True)

    def on_message(_client: mqtt.Client, _userdata: object, message: mqtt.MQTTMessage) -> None:
        try:
            item = describe(message.topic, message.payload)
        except (ota.OtaProtocolError, v3.V3ProtocolError) as exc:
            item = {"event": "invalid_ota_frame", "error": str(exc),
                    "bytes": len(message.payload)}
        if item is not None:
            item["at"] = datetime.now(timezone.utc).isoformat(timespec="milliseconds")
            item["topic"] = message.topic
            print(json.dumps(item, ensure_ascii=False), flush=True)

    client.on_connect = on_connect
    client.on_message = on_message
    client.connect(args.host, args.port, keepalive=30)
    client.loop_forever()


if __name__ == "__main__":
    main()
