"""Конфигурация мини-сервера."""
import os

BASE_DIR = os.path.dirname(os.path.abspath(__file__))
DATA_DIR = os.path.join(BASE_DIR, "data")
DB_PATH = os.environ.get("MINITG_DB", os.path.join(DATA_DIR, "minitg.sqlite3"))
CATALOG_JSON = os.environ.get("MINITG_CATALOG", os.path.join(DATA_DIR, "catalog.json"))

# Секрет для подписи токенов (в продакшене задайте через переменную окружения)
SECRET_KEY = os.environ.get("MINITG_SECRET", "change-me-in-production")

# Ключ администратора для /admin/* эндпоинтов
ADMIN_KEY = os.environ.get("MINITG_ADMIN_KEY", "admin-key-change-me")

HOST = os.environ.get("MINITG_HOST", "0.0.0.0")
PORT = int(os.environ.get("MINITG_PORT", "8000"))
