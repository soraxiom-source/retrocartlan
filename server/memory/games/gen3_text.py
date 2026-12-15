"""第 3 世代ポケモン (GBA) の文字コード。日本版と海外版で表が違う。0xFF が終わり。"""

_HIRA = ("あいうえおかきくけこさしすせそたちつてとなにぬねのはひふへほまみむめもやゆよらりるれろわをん"
         "ぁぃぅぇぉゃゅょがぎぐげござじずぜぞだぢづでどばびぶべぼぱぴぷぺぽっ")
_KATA = ("アイウエオカキクケコサシスセソタチツテトナニヌネノハヒフヘホマミムメモヤユヨラリルレロワヲン"
         "ァィゥェォャュョガギグゲゴザジズゼゾダヂヅデドバビブベボパピプペポッ")
assert len(_HIRA) == 80 and len(_KATA) == 80

JP = {0x00: "　"}
for i, ch in enumerate(_HIRA):
    JP[0x01 + i] = ch
for i, ch in enumerate(_KATA):
    JP[0x51 + i] = ch
_COMMON = {}
for i in range(10):
    _COMMON[0xA1 + i] = str(i)
for i in range(26):
    _COMMON[0xBB + i] = chr(ord("A") + i)
    _COMMON[0xD5 + i] = chr(ord("a") + i)
JP.update({k: v for k, v in _COMMON.items()})
JP.update({0xAB: "！", 0xAC: "？", 0xAD: "。", 0xAE: "ー", 0xAF: "・", 0xB0: "‥", 0xB1: "『", 0xB2: "』",
           0xB3: "「", 0xB4: "」", 0xB5: "♂", 0xB6: "♀", 0xB8: ".", 0xBA: "/"})

EN = {0x00: " "}
EN.update(_COMMON)
EN.update({0xAB: "!", 0xAC: "?", 0xAD: ".", 0xAE: "-", 0xB0: "…", 0xB1: "“", 0xB2: "”", 0xB3: "‘", 0xB4: "'",
           0xB5: "♂", 0xB6: "♀", 0xB8: ",", 0xBA: "/"})


def decode(raw, japanese=True):
    table = JP if japanese else EN
    out = []
    for b in raw:
        if b == 0xFF:
            break
        out.append(table.get(b, "?"))
    return "".join(out).rstrip("　 ")


def encode(text, length, japanese=True):
    """文字列をゲームの文字コードにする (足りない分は 0xFF で埋める)。"""
    rev = {v: k for k, v in (JP if japanese else EN).items()}
    out = bytes(rev[ch] for ch in text)[:length]
    return out + b"\xFF" * (length - len(out))
