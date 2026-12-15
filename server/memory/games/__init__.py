from .base import GameDefinition, GameError  # noqa: F401
from .pokemon_gen3 import PokemonGen3

GAMES = [PokemonGen3]


def detect(info):
    """つなぎ先の HELLO 情報 (game_code など) から、合うゲーム定義を選ぶ。無ければ None。"""
    for g in GAMES:
        if g.matches(info):
            return g(info)
    return None
