"""Слой работы с SQLite: пользователи, чаты, сообщения."""
import json
import sqlite3
import time

from config import DB_PATH

SCHEMA = """
CREATE TABLE IF NOT EXISTS users (
    login       TEXT PRIMARY KEY,
    pass_hash   TEXT NOT NULL,
    role        TEXT NOT NULL DEFAULT 'user',          -- 'user' | 'admin'
    display_name TEXT,
    created_at  REAL NOT NULL
);

CREATE TABLE IF NOT EXISTS chats (
    id          INTEGER PRIMARY KEY AUTOINCREMENT,
    title       TEXT NOT NULL,
    description TEXT DEFAULT '',
    category    TEXT DEFAULT 'general',
    tier        TEXT NOT NULL DEFAULT 'standard',      -- 'standard' | 'admin'
    approved    INTEGER NOT NULL DEFAULT 0,            -- 1 = чат утверждён и виден клиентам
    sort_order  INTEGER NOT NULL DEFAULT 0
);

CREATE TABLE IF NOT EXISTS chat_access (
    chat_id     INTEGER NOT NULL REFERENCES chats(id),
    login       TEXT    NOT NULL REFERENCES users(login),
    PRIMARY KEY (chat_id, login)
);

CREATE TABLE IF NOT EXISTS messages (
    id          INTEGER PRIMARY KEY AUTOINCREMENT,
    chat_id     INTEGER NOT NULL REFERENCES chats(id),
    author      TEXT NOT NULL,
    text        TEXT NOT NULL,
    ts          REAL NOT NULL,
    edited      INTEGER NOT NULL DEFAULT 0
);
CREATE INDEX IF NOT EXISTS idx_messages_chat_ts ON messages(chat_id, ts);
"""


def connect() -> sqlite3.Connection:
    conn = sqlite3.connect(DB_PATH)
    conn.row_factory = sqlite3.Row
    conn.execute("PRAGMA foreign_keys = ON")
    return conn


def init_db():
    with connect() as conn:
        conn.executescript(SCHEMA)


# ---------- Пользователи ----------

def hash_password(password: str) -> str:
    import hashlib
    return hashlib.sha256(("minitg::" + password).encode()).hexdigest()


def create_user(login: str, password: str, role: str = "user", display_name: str = ""):
    with connect() as conn:
        conn.execute(
            "INSERT OR REPLACE INTO users (login, pass_hash, role, display_name, created_at) VALUES (?,?,?,?,?)",
            (login, hash_password(password), role, display_name or login, time.time()),
        )


def get_user(login: str):
    with connect() as conn:
        row = conn.execute("SELECT * FROM users WHERE login = ?", (login,)).fetchone()
        return dict(row) if row else None


def check_password(login: str, password: str) -> bool:
    u = get_user(login)
    return bool(u) and u["pass_hash"] == hash_password(password)


def list_users():
    with connect() as conn:
        rows = conn.execute("SELECT login, role, display_name FROM users").fetchall()
        return [dict(r) for r in rows]


# ---------- Чаты ----------

def upsert_chat(title, tier="standard", approved=True, category="general",
                description="", sort_order=0, chat_id=None):
    with connect() as conn:
        if chat_id:
            conn.execute(
                "UPDATE chats SET title=?, tier=?, approved=?, category=?, description=?, sort_order=? WHERE id=?",
                (title, tier, int(approved), category, description, sort_order, chat_id))
            return chat_id
        cur = conn.execute(
            "INSERT INTO chats (title, tier, approved, category, description, sort_order) VALUES (?,?,?,?,?,?)",
            (title, tier, int(approved), category, description, sort_order))
        return cur.lastrowid


def set_chat_approved(chat_id: int, approved: bool):
    with connect() as conn:
        conn.execute("UPDATE chats SET approved=? WHERE id=?", (int(approved), chat_id))


def delete_chat(chat_id: int):
    with connect() as conn:
        conn.execute("DELETE FROM chat_access WHERE chat_id=?", (chat_id,))
        conn.execute("DELETE FROM messages WHERE chat_id=?", (chat_id,))
        conn.execute("DELETE FROM chats WHERE id=?", (chat_id,))


def visible_chats_for(login: str, role: str):
    """Список утверждённых чатов, доступных данному пользователю."""
    with connect() as conn:
        if role == "admin":
            rows = conn.execute(
                """SELECT c.* FROM chats c
                   LEFT JOIN chat_access a ON a.chat_id = c.id AND a.login = ?
                   WHERE c.approved = 1 AND (c.tier = 'admin' OR c.tier = 'standard' OR a.login IS NOT NULL)
                   ORDER BY c.sort_order, c.title""", (login,)).fetchall()
        else:
            rows = conn.execute(
                """SELECT DISTINCT c.* FROM chats c
                   LEFT JOIN chat_access a ON a.chat_id = c.id AND a.login = ?
                   WHERE c.approved = 1 AND (c.tier = 'standard' OR a.login IS NOT NULL)
                   ORDER BY c.sort_order, c.title""", (login,)).fetchall()
        return [dict(r) for r in rows]


def can_read_chat(conn, login: str, role: str, chat_id: int) -> bool:
    row = conn.execute("SELECT * FROM chats WHERE id=?", (chat_id,)).fetchone()
    if not row or not row["approved"]:
        return False
    if role == "admin":
        return True
    if row["tier"] == "standard":
        return True
    acc = conn.execute(
        "SELECT 1 FROM chat_access WHERE chat_id=? AND login=?", (chat_id, login)).fetchone()
    return acc is not None


def grant_access(login: str, chat_id: int):
    with connect() as conn:
        conn.execute("INSERT OR IGNORE INTO chat_access (chat_id, login) VALUES (?,?)", (chat_id, login))


def revoke_access(login: str, chat_id: int):
    with connect() as conn:
        conn.execute("DELETE FROM chat_access WHERE chat_id=? AND login=?", (chat_id, login))


def chat_last_message(chat_id: int):
    with connect() as conn:
        row = conn.execute(
            "SELECT * FROM messages WHERE chat_id=? ORDER BY ts DESC LIMIT 1", (chat_id,)).fetchone()
        return dict(row) if row else None


# ---------- Сообщения ----------

def add_message(chat_id: int, author: str, text: str, ts: float = None):
    with connect() as conn:
        cur = conn.execute(
            "INSERT INTO messages (chat_id, author, text, ts) VALUES (?,?,?,?)",
            (chat_id, author, text, ts or time.time()))
        return cur.lastrowid


def get_messages(chat_id: int, after_id: int = 0, limit: int = 100):
    with connect() as conn:
        rows = conn.execute(
            "SELECT * FROM messages WHERE chat_id=? AND id > ? ORDER BY id ASC LIMIT ?",
            (chat_id, after_id, limit)).fetchall()
        return [dict(r) for r in rows]
