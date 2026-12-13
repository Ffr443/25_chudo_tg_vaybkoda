"""Мини-сервер для кроссплатформенного мини-клиента Telegram.

Протокол (JSON поверх HTTP):
  POST /api/auth          {login, password}            -> {token, role}
  GET  /api/chats         Authorization: Bearer <token> -> список утверждённых чатов
  GET  /api/messages      ?chat_id=&after_id=&limit=    -> история/инкрементальная выборка
  POST /api/messages      {chat_id, text}               -> отправка сообщения
  GET  /api/stream        ?chat_id=  (SSE)              -> живой поток новых сообщений

Администрирование (заголовок X-Admin-Key):
  POST   /admin/chats            создать/обновить чат
  POST   /admin/chats/approve    утвердить/запретить чат
  DELETE /admin/chats/{id}       удалить чат
  POST   /admin/users            создать пользователя (role=user|admin)
  POST   /admin/access           выдать доступ к чату конкретному юзеру
  GET    /admin/overview         сводка

Также при старте сервер подхватывает data/catalog.json — декларативный
список чатов (утверждаются автоматически).
"""
import hashlib
import hmac
import json
import os
import time
from typing import Optional

from fastapi import FastAPI, Header, HTTPException, Query, Request
from fastapi.responses import StreamingResponse
from pydantic import BaseModel

import db
from config import ADMIN_KEY, CATALOG_JSON, SECRET_KEY

app = FastAPI(title="MiniTG server", version="0.1.0")


# ---------------- Токены (подписанные, без state на сервере) ----------------

def make_token(login: str, role: str) -> str:
    exp = int(time.time()) + 7 * 86400
    payload = f"{login}|{role}|{exp}"
    sig = hmac.new(SECRET_KEY.encode(), payload.encode(), hashlib.sha256).hexdigest()[:32]
    return f"{payload}|{sig}"


def parse_token(token: str):
    parts = token.split("|")
    if len(parts) != 4:
        return None
    login, role, exp, sig = parts
    payload = f"{login}|{role}|{exp}"
    want = hmac.new(SECRET_KEY.encode(), payload.encode(), hashlib.sha256).hexdigest()[:32]
    if not hmac.compare_digest(sig, want) or int(exp) < time.time():
        return None
    return login, role


def require_auth(authorization: Optional[str]):
    if not authorization or not authorization.startswith("Bearer "):
        raise HTTPException(401, "missing bearer token")
    parsed = parse_token(authorization[7:])
    if not parsed:
        raise HTTPException(401, "invalid or expired token")
    return parsed


def require_admin_key(x_admin_key: Optional[str]):
    if x_admin_key != ADMIN_KEY:
        raise HTTPException(403, "bad admin key")


# ---------------- Модели ----------------

class AuthReq(BaseModel):
    login: str
    password: str


class ChatReq(BaseModel):
    title: str
    tier: str = "standard"           # standard | admin
    category: str = "general"
    description: str = ""
    sort_order: int = 0
    approved: bool = True
    chat_id: Optional[int] = None


class ApproveReq(BaseModel):
    chat_id: int
    approved: bool


class UserReq(BaseModel):
    login: str
    password: str
    role: str = "user"
    display_name: str = ""


class AccessReq(BaseModel):
    login: str
    chat_id: int


class SendReq(BaseModel):
    chat_id: int
    text: str


# ---------------- API для клиентов ----------------

@app.post("/api/auth")
def auth(req: AuthReq):
    if not db.check_password(req.login, req.password):
        raise HTTPException(401, "wrong login or password")
    u = db.get_user(req.login)
    return {"token": make_token(u["login"], u["role"]),
            "role": u["role"], "display_name": u["display_name"]}


@app.get("/api/chats")
def chats(authorization: str = Header(None)):
    login, role = require_auth(authorization)
    result = []
    for c in db.visible_chats_for(login, role):
        last = db.chat_last_message(c["id"])
        result.append({
            "id": c["id"], "title": c["title"], "description": c["description"],
            "category": c["category"], "tier": c["tier"], "sort_order": c["sort_order"],
            "last_message": ({"author": last["author"], "text": last["text"][:80],
                              "ts": last["ts"]} if last else None),
        })
    return {"chats": result, "role": role}


@app.get("/api/messages")
def messages(chat_id: int = Query(...), after_id: int = 0, limit: int = 100,
             authorization: str = Header(None)):
    login, role = require_auth(authorization)
    conn = db.connect()
    ok = db.can_read_chat(conn, login, role, chat_id)
    conn.close()
    if not ok:
        raise HTTPException(403, "chat not approved or access denied")
    return {"messages": db.get_messages(chat_id, after_id, min(limit, 500))}


@app.post("/api/messages")
def send(req: SendReq, authorization: str = Header(None)):
    login, role = require_auth(authorization)
    conn = db.connect()
    ok = db.can_read_chat(conn, login, role, req.chat_id)
    conn.close()
    if not ok:
        raise HTTPException(403, "chat not approved or access denied")
    if not req.text.strip():
        raise HTTPException(400, "empty message")
    mid = db.add_message(req.chat_id, login, req.text.strip()[:4096])
    return {"id": mid}


@app.get("/api/stream")
async def stream(request: Request, chat_id: int = Query(...),
                 authorization: str = Header(None)):
    login, role = require_auth(authorization)
    conn = db.connect()
    ok = db.can_read_chat(conn, login, role, chat_id)
    last_id = conn.execute(
        "SELECT COALESCE(MAX(id),0) m FROM messages WHERE chat_id=?", (chat_id,)).fetchone()["m"]
    conn.close()
    if not ok:
        raise HTTPException(403, "chat not approved or access denied")

    async def gen():
        nonlocal last_id
        yield "event: hello\ndata: {}\n\n"
        while True:
            if await request.is_disconnected():
                break
            await asyncio_sleep(1.0)
            rows = db.get_messages(chat_id, last_id, 200)
            for r in rows:
                last_id = r["id"]
                yield f"event: message\ndata: {json.dumps(r, ensure_ascii=False)}\n\n"

    return StreamingResponse(gen(), media_type="text/event-stream")


def asyncio_sleep(sec: float):
    import asyncio
    return asyncio.sleep(sec)


# ---------------- Админ API ----------------

@app.post("/admin/chats")
def admin_chat(req: ChatReq, x_admin_key: str = Header(None)):
    require_admin_key(x_admin_key)
    cid = db.upsert_chat(req.title, req.tier, req.approved, req.category,
                         req.description, req.sort_order, req.chat_id)
    return {"chat_id": cid}


@app.post("/admin/chats/approve")
def admin_approve(req: ApproveReq, x_admin_key: str = Header(None)):
    require_admin_key(x_admin_key)
    db.set_chat_approved(req.chat_id, req.approved)
    return {"ok": True}


@app.delete("/admin/chats/{chat_id}")
def admin_delete(chat_id: int, x_admin_key: str = Header(None)):
    require_admin_key(x_admin_key)
    db.delete_chat(chat_id)
    return {"ok": True}


@app.post("/admin/users")
def admin_user(req: UserReq, x_admin_key: str = Header(None)):
    require_admin_key(x_admin_key)
    db.create_user(req.login, req.password, req.role, req.display_name)
    return {"ok": True}


@app.post("/admin/access")
def admin_access(req: AccessReq, x_admin_key: str = Header(None)):
    require_admin_key(x_admin_key)
    db.grant_access(req.login, req.chat_id)
    return {"ok": True}


@app.get("/admin/overview")
def admin_overview(x_admin_key: str = Header(None)):
    require_admin_key(x_admin_key)
    conn = db.connect()
    chats = [dict(r) for r in conn.execute("SELECT * FROM chats").fetchall()]
    conn.close()
    return {"users": db.list_users(), "chats": chats}


# ---------------- Catalog JSON bootstrap ----------------

def load_catalog():
    if not os.path.exists(CATALOG_JSON):
        return
    with open(CATALOG_JSON, encoding="utf-8") as f:
        data = json.load(f)
    for i, c in enumerate(data.get("chats", [])):
        db.upsert_chat(c["title"], c.get("tier", "standard"),
                       c.get("approved", True), c.get("category", "general"),
                       c.get("description", ""), c.get("sort_order", i))
    for u in data.get("users", []):
        db.create_user(u["login"], u["password"], u.get("role", "user"),
                       u.get("display_name", ""))


db.init_db()
load_catalog()

if __name__ == "__main__":
    import uvicorn
    from config import HOST, PORT
    uvicorn.run(app, host=HOST, port=PORT)
