"""装置ドライバの登録。設定ファイルの device.type で選ぶ。"""


def create(kind, **kw):
    if kind == "retrofreak":
        from .retrofreak import RetroFreakReader
        return RetroFreakReader(**kw)
    if kind == "mock":
        from .mock import MockReader
        return MockReader(**kw)
    if kind == "gbalink":
        from .gbalink import GbaLinkReader
        return GbaLinkReader(**kw)
    raise ValueError(f"未知の装置: {kind}")


KINDS = ("retrofreak", "mock", "gbalink")
