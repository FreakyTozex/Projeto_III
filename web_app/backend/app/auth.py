from dataclasses import dataclass
import hmac
from typing import Literal

from fastapi import Depends, HTTPException, Request
from itsdangerous import BadSignature, URLSafeTimedSerializer

from .config import settings

COOKIE_NAME = "atm_session"
Role = Literal["admin", "user"]


@dataclass(frozen=True)
class AuthUser:
    username: str
    role: Role


def auth_is_configured() -> bool:
    usernames = (settings.auth_admin_username, settings.auth_user_username)
    return (
        len(settings.auth_secret_key) >= 32
        and bool(settings.auth_admin_password)
        and bool(settings.auth_user_password)
        and all(usernames)
        and usernames[0] != usernames[1]
    )


def authenticate(username: str, password: str) -> AuthUser | None:
    if not auth_is_configured():
        return None

    supplied_username = username.encode("utf-8")
    supplied_password = password.encode("utf-8")
    accounts: tuple[tuple[str, str, Role], ...] = (
        (settings.auth_admin_username, settings.auth_admin_password, "admin"),
        (settings.auth_user_username, settings.auth_user_password, "user"),
    )
    for configured_username, configured_password, role in accounts:
        username_matches = hmac.compare_digest(supplied_username, configured_username.encode("utf-8"))
        password_matches = hmac.compare_digest(supplied_password, configured_password.encode("utf-8"))
        if username_matches and password_matches:
            return AuthUser(username=configured_username, role=role)
    return None


def create_session_token(user: AuthUser) -> str:
    serializer = URLSafeTimedSerializer(settings.auth_secret_key, salt="atm-web-session")
    return serializer.dumps({"username": user.username, "role": user.role})


def user_from_token(token: str | None) -> AuthUser | None:
    if not token or not auth_is_configured():
        return None
    serializer = URLSafeTimedSerializer(settings.auth_secret_key, salt="atm-web-session")
    try:
        payload = serializer.loads(token, max_age=settings.auth_session_seconds)
    except BadSignature:
        return None
    username = payload.get("username")
    role = payload.get("role")
    if not isinstance(username, str) or role not in ("admin", "user"):
        return None
    return AuthUser(username=username, role=role)


async def get_current_user(request: Request) -> AuthUser:
    user = user_from_token(request.cookies.get(COOKIE_NAME))
    if user is None:
        raise HTTPException(status_code=401, detail="Sessão inválida ou expirada")
    return user


async def require_admin(user: AuthUser = Depends(get_current_user)) -> AuthUser:
    if user.role != "admin":
        raise HTTPException(status_code=403, detail="Esta operação requer privilégios de administrador")
    return user


