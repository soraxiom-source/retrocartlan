"""ゲーム定義の共通部分。"""


class GameError(Exception):
    pass


class GameDefinition:
    id = "base"
    name = ""
    # 書き換えできる項目: {"項目名": "説明"}。UI はこれを見て編集欄を出す
    editable = {}

    def __init__(self, info):
        self.info = info

    @classmethod
    def matches(cls, info):
        return False

    def snapshot(self, mem):
        """mem (MemoryAdapter) から読んで、JSON にできる dict を返す。"""
        raise NotImplementedError

    def write(self, mem, target, field, value):
        raise GameError("このゲームは書き換えに対応していません")

    def describe(self):
        return {"id": self.id, "name": self.name, "editable": self.editable}
