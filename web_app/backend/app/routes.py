from datetime import date, datetime, timedelta, timezone
from typing import Literal
from uuid import uuid4

from fastapi import APIRouter, Depends, HTTPException, Query, Response
from sqlalchemy import delete, func, or_, select
from sqlalchemy.exc import IntegrityError
from sqlalchemy.ext.asyncio import AsyncSession

from .db import get_session
from .auth import (
    COOKIE_NAME,
    AuthUser,
    authenticate,
    auth_is_configured,
    create_session_token,
    get_current_user,
    require_admin,
)
from .config import settings
from .models import Card, Device, Event
from .mqtt import mqtt_service
from .schemas import CardIn, CardOut, Command, DailyStat, DeviceOut, EventOut, LoginRequest
from .ws import manager

router = APIRouter(prefix="/api")


@router.post("/auth/login")
async def login(body: LoginRequest, response: Response):
    if not auth_is_configured():
        raise HTTPException(status_code=503, detail="Configura as credenciais de autenticação no .env")
    user = authenticate(body.username, body.password)
    if user is None:
        raise HTTPException(status_code=401, detail="Utilizador ou palavra-passe inválidos")
    response.set_cookie(
        key=COOKIE_NAME,
        value=create_session_token(user),
        max_age=settings.auth_session_seconds,
        httponly=True,
        secure=settings.auth_cookie_secure,
        samesite="strict",
        path="/",
    )
    return {"username": user.username, "role": user.role}


@router.get("/auth/me")
async def current_session(user: AuthUser = Depends(get_current_user)):
    return {"username": user.username, "role": user.role}


@router.post("/auth/logout", status_code=204)
async def logout(response: Response, _user: AuthUser = Depends(get_current_user)):
    response.delete_cookie(key=COOKIE_NAME, path="/", httponly=True, secure=settings.auth_cookie_secure, samesite="strict")


@router.get("/events", response_model=list[EventOut])
async def list_events(
    kind: Literal["access", "command"] | None = None,
    device_id: str | None = None,
    limit: int = Query(100, le=500),
    session: AsyncSession = Depends(get_session),
    _user: AuthUser = Depends(get_current_user),
):
    # só os tipos que o sistema usa hoje (ignora registos antigos de versões anteriores)
    q = select(Event).where(Event.kind.in_(["access", "command"])).order_by(Event.ts.desc()).limit(limit)
    if kind:
        q = q.where(Event.kind == kind)
    if device_id:
        q = q.where(Event.device_id == device_id)
    return (await session.scalars(q)).all()


@router.get("/devices", response_model=list[DeviceOut])
async def list_devices(
    session: AsyncSession = Depends(get_session),
    _user: AuthUser = Depends(get_current_user),
):
    return (await session.scalars(select(Device).order_by(Device.device_id))).all()


@router.post("/devices/{device_id}/cmd", status_code=202)
async def send_command(
    device_id: str,
    cmd: Command,
    session: AsyncSession = Depends(get_session),
    user: AuthUser = Depends(get_current_user),
):
    if cmd.action in {"lock", "unlock"} and user.role != "admin":
        raise HTTPException(status_code=403, detail="Só um administrador pode bloquear ou desbloquear o acesso")
    device = await session.get(Device, device_id)
    if device is None:
        raise HTTPException(404, "Caixa desconhecida")
    if not device.online:
        raise HTTPException(409, "A caixa está offline")
    try:
        await mqtt_service.publish(f"atm/{device_id}/cmd", {"action": cmd.action})
    except RuntimeError as exc:
        raise HTTPException(503, str(exc))

    # auditoria do comando (user_id fica por preencher até haver autenticação)
    event = Event(
        event_id=str(uuid4()),
        device_id=device_id,
        kind="command",
        ts=datetime.now(timezone.utc),
        user_id=user.username,
        success=True,
        action=cmd.action,
    )
    if cmd.action == "lock":
        device.locked = True
    elif cmd.action == "unlock":
        device.locked = False
    # "open" aciona o trinco por 3 s sem alterar o estado de bloqueio.
    session.add(event)
    await session.commit()
    await session.refresh(event)
    await session.refresh(device)
    await manager.broadcast({"type": "event", "data": EventOut.model_validate(event).model_dump(mode="json")})
    await manager.broadcast({"type": "status", "data": DeviceOut.model_validate(device).model_dump(mode="json")})
    return {"sent": cmd.action}


@router.get("/stats/daily", response_model=list[DailyStat])
async def daily_stats(
    days: int = Query(14, ge=1, le=90),
    session: AsyncSession = Depends(get_session),
    _user: AuthUser = Depends(get_current_user),
):
    today = datetime.now(timezone.utc).date()
    first = today - timedelta(days=days - 1)
    since = datetime(first.year, first.month, first.day, tzinfo=timezone.utc)
    not_locked = or_(Event.reason.is_(None), Event.reason != "locked")
    day = func.date_trunc("day", Event.ts)
    q = (
        select(
            day.label("day"),
            func.count().filter(Event.success.is_(True)).label("opened"),
            func.count().filter(Event.success.is_(False), not_locked).label("denied"),
            func.count().filter(Event.reason == "locked").label("lockouts"),
        )
        .where(Event.kind == "access", Event.ts >= since)
        .group_by(day)
    )
    stats: dict[date, DailyStat] = {
        first + timedelta(days=i): DailyStat(day=first + timedelta(days=i), opened=0, denied=0, lockouts=0)
        for i in range(days)  # dias sem eventos aparecem a zero
    }
    for d, opened, denied, lockouts in (await session.execute(q)).all():
        stats[d.date()] = DailyStat(day=d.date(), opened=opened, denied=denied, lockouts=lockouts)
    return [stats[k] for k in sorted(stats)]


@router.get("/cards", response_model=list[CardOut])
async def list_cards(
    session: AsyncSession = Depends(get_session),
    _user: AuthUser = Depends(require_admin),
):
    return (await session.scalars(select(Card).order_by(Card.name))).all()


@router.post("/cards", response_model=CardOut, status_code=201)
async def add_card(
    body: CardIn,
    session: AsyncSession = Depends(get_session),
    _user: AuthUser = Depends(require_admin),
):
    card = Card(uid_hash=body.uid_hash, name=body.name)
    session.add(card)
    try:
        await session.commit()
    except IntegrityError:
        await session.rollback()
        raise HTTPException(409, "Este cartão já está registado")
    return card


@router.delete("/cards/{card_id}", status_code=204)
async def remove_card(
    card_id: int,
    session: AsyncSession = Depends(get_session),
    _user: AuthUser = Depends(require_admin),
):
    await session.execute(delete(Card).where(Card.id == card_id))
    await session.commit()
