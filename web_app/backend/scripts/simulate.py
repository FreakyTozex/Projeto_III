"""Simula um ESP32 com o contrato atual: eventos de acesso, estado e comandos lock/unlock.
Uso:  python scripts/simulate.py [device_id]
"""
import asyncio
import json
import os
import random
import sys
import uuid
from datetime import datetime, timezone

import aiomqtt

DEVICE = sys.argv[1] if len(sys.argv) > 1 else "atm-01"
BASE = f"atm/{DEVICE}"
USERS = ["Admin", "Convidado"]
state = {"door_open": False, "locked": False}


def now() -> str:
    return datetime.now(timezone.utc).isoformat()


async def publish_status(c: aiomqtt.Client, **changes) -> None:
    state.update(changes)
    await c.publish(f"{BASE}/status", json.dumps({"online": True, **state}), qos=1, retain=True)


async def publish_access(c: aiomqtt.Client, success: bool, user: str | None = None, reason: str | None = None) -> None:
    payload = {"event_id": str(uuid.uuid4()), "ts": now(), "user_id": user, "success": success}
    if reason:
        payload["reason"] = reason
    await c.publish(f"{BASE}/events/access", json.dumps(payload), qos=1)


async def listen_commands(c: aiomqtt.Client) -> None:
    async for msg in c.messages:
        action = json.loads(msg.payload).get("action")
        print("comando recebido:", action)
        if action == "lock":
            await publish_status(c, locked=True, door_open=False)
        elif action == "unlock":
            await publish_status(c, locked=False)
        elif action == "open":
            await publish_status(c, door_open=True)
            await asyncio.sleep(3)
            await publish_status(c, door_open=False)


async def main() -> None:
    will = aiomqtt.Will(f"{BASE}/status", json.dumps({"online": False, "door_open": False}), qos=1, retain=True)
    async with aiomqtt.Client(
        os.getenv("MQTT_HOST", "localhost"),
        username=os.getenv("MQTT_USER") or None,
        password=os.getenv("MQTT_PASSWORD") or None,
        will=will,
    ) as c:
        await c.subscribe(f"{BASE}/cmd", qos=1)
        listener = asyncio.create_task(listen_commands(c))
        await publish_status(c)
        fails = 0
        try:
            while True:
                await asyncio.sleep(random.uniform(2, 5))
                if state["locked"]:
                    continue
                if random.random() < 0.65:  # abertura autorizada
                    fails = 0
                    await publish_access(c, True, random.choice(USERS))
                    await publish_status(c, door_open=True)
                    await asyncio.sleep(3)  # o trinco fica 3 s liberado
                    await publish_status(c, door_open=False)
                else:  # acesso recusado
                    fails += 1
                    reason = random.choice(["wrong_pin", "unknown_card", "revoked"])
                    await publish_access(c, False, "Antigo" if reason == "revoked" else None, reason)
                    if fails >= 3:  # bloqueio automático de 30 s
                        fails = 0
                        await publish_access(c, False, None, "locked")
                        await publish_status(c, locked=True)
                        await asyncio.sleep(30)
                        await publish_status(c, locked=False)
        finally:
            listener.cancel()


asyncio.run(main(), loop_factory=asyncio.SelectorEventLoop)  # necessário no Windows
