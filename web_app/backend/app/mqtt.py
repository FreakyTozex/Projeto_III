import asyncio
import json
import logging
import re
from datetime import datetime, timezone

import aiomqtt
from pydantic import ValidationError
from sqlalchemy.dialects.postgresql import insert

from .config import settings
from .db import SessionLocal
from .models import Device, Event
from .schemas import AccessEvent, DeviceOut, EventOut, StatusPayload
from .ws import manager

log = logging.getLogger("mqtt")
DEVICE_ID_RE = re.compile(r"^[A-Za-z0-9_-]{1,64}$")


async def handle_access(device_id: str, data: dict) -> None:
    ev = AccessEvent.model_validate(data)
    row = {
        "event_id": ev.event_id,
        "device_id": device_id,
        "kind": "access",
        "ts": ev.ts,
        "user_id": ev.user_id,
        "success": ev.success,
        "reason": None if ev.success else ev.reason,
    }
    async with SessionLocal() as session:
        stmt = (
            insert(Event)
            .values(**row)
            .on_conflict_do_nothing(index_elements=["event_id"])  # QoS 1 pode duplicar
            .returning(Event)
        )
        event = (await session.execute(stmt)).scalar_one_or_none()
        await session.commit()
    if event is None:
        return  # duplicado, já processado
    await manager.broadcast(
        {"type": "event", "data": EventOut.model_validate(event).model_dump(mode="json")}
    )


async def handle_status(device_id: str, data: dict) -> None:
    status = StatusPayload.model_validate(data)
    values = {
        "device_id": device_id,
        "online": status.online,
        "door_open": status.door_open,
        "last_seen": datetime.now(timezone.utc),
    }
    if status.locked is not None:  # só sobrescreve se o firmware o enviar
        values["locked"] = status.locked
    async with SessionLocal() as session:
        stmt = insert(Device).values(**values)
        stmt = stmt.on_conflict_do_update(index_elements=["device_id"], set_=values).returning(Device)
        device = (await session.execute(stmt)).scalar_one()
        await session.commit()
    await manager.broadcast(
        {"type": "status", "data": DeviceOut.model_validate(device).model_dump(mode="json")}
    )


async def handle_message(topic: str, payload: bytes) -> None:
    # atm/{device_id}/events/access  |  atm/{device_id}/status
    parts = topic.split("/")
    if len(parts) < 3 or parts[0] != "atm" or not DEVICE_ID_RE.match(parts[1]):
        return
    device_id = parts[1]
    try:
        data = json.loads(payload)
        if parts[2] == "status" and len(parts) == 3:
            await handle_status(device_id, data)
        elif parts[2] == "events" and len(parts) == 4 and parts[3] == "access":
            await handle_access(device_id, data)
        else:
            log.debug("Tópico ignorado: %s", topic)
    except (json.JSONDecodeError, ValidationError) as exc:
        log.warning("Payload inválido em %s: %s", topic, exc)


class MqttService:
    def __init__(self) -> None:
        self._client: aiomqtt.Client | None = None

    async def run(self) -> None:
        """Liga-se ao broker, subscreve e reconecta automaticamente."""
        while True:
            try:
                async with aiomqtt.Client(
                    hostname=settings.mqtt_host,
                    port=settings.mqtt_port,
                    username=settings.mqtt_user,
                    password=settings.mqtt_password,
                    identifier="atm-backend",
                    clean_session=False,  # o broker guarda eventos QoS 1 enquanto estivermos em baixo
                ) as client:
                    self._client = client
                    await client.subscribe("atm/+/events/access", qos=1)
                    await client.subscribe("atm/+/status", qos=1)
                    log.info("Ligado ao broker MQTT")
                    async for message in client.messages:
                        try:
                            await handle_message(str(message.topic), message.payload)
                        except Exception:
                            log.exception("Erro ao processar %s", message.topic)
            except aiomqtt.MqttError as exc:
                log.warning("MQTT desligado (%s). A tentar de novo em 5 s", exc)
                self._client = None
                await asyncio.sleep(5)

    async def publish(self, topic: str, payload: dict, qos: int = 1) -> None:
        if self._client is None:
            raise RuntimeError("Broker MQTT indisponível")
        await self._client.publish(topic, json.dumps(payload), qos=qos)


mqtt_service = MqttService()
