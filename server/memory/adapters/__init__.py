from .base import AdapterError, MemoryAdapter  # noqa: F401
from .rclmem import RclMemAdapter
from .sysbotbase import SysBotBaseAdapter

KINDS = {"rclmem": RclMemAdapter, "sysbotbase": SysBotBaseAdapter}


def create(kind, **opts):
    if kind not in KINDS:
        raise AdapterError(f"知らないつなぎ先です: {kind}")
    return KINDS[kind](**opts)
