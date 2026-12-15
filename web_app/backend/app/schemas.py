from datetime import date, datetime
from typing import Literal

from pydantic import BaseModel, ConfigDict, Field


# ---------- Payloads recebidos do ESP32 ----------
class AccessEvent(BaseModel):
    event_id: str = Field(min_length=8, max_length=64)
    ts: datetime
    user_id: str | None = Field(default=None, max_length=64)  # nome; null se desconhecido
    success: bool
    # Só quando success=false: wrong_pin | unknown_card | revoked | locked
    reason: str | None = Field(default=None, max_length=32)


class StatusPayload(BaseModel):
    online: bool
    door_open: bool = False  # sem sensor de porta: significa "trinco liberado"
    locked: bool | None = None  # opcional; se o firmware não enviar, mantém-se o último valor


# ---------- Respostas da API ----------
class EventOut(BaseModel):
    model_config = ConfigDict(from_attributes=True)

    id: int
    event_id: str
    device_id: str
    kind: str  # access | command
    ts: datetime
    user_id: str | None
    success: bool | None
    reason: str | None
    action: str | None  # lock | unlock (só em kind=command)


class DeviceOut(BaseModel):
    model_config = ConfigDict(from_attributes=True)

    device_id: str
    online: bool
    door_open: bool
    locked: bool
    last_seen: datetime | None


class DailyStat(BaseModel):
    day: date
    opened: int  # aberturas autorizadas
    denied: int  # acessos recusados (sem contar bloqueios)
    lockouts: int  # bloqueios por tentativas falhadas


class CardIn(BaseModel):
    uid_hash: str
    name: str


class CardOut(CardIn):
    model_config = ConfigDict(from_attributes=True)

    id: int
    active: bool


class Command(BaseModel):
    action: Literal["lock", "unlock", "open"]


class LoginRequest(BaseModel):
    username: str = Field(min_length=1, max_length=64)
    password: str = Field(min_length=1, max_length=256)
