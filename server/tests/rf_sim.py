"""
レトロフリーク アダプターの USB 応答を真似る模擬装置 (GBA カートリッジだけ)。
RetroFreakReader が rfdump を正しく呼べているかを、実機なしで確かめるために使う。
応答の形は retrofreak-app/tests/test_sim.py と同じ (実機での通信記録に合わせたもの)。
"""

import struct

CMD_GBA_ROM, CMD_GBA_SRAM, CMD_GBA_SRAM_WRITE, CMD_GBA_FLASH_ID = 0x1F, 0x20, 0x21, 0x26


class RfSim:
    def __init__(self, cart_type, rom=b"", save=b""):
        self.cart, self.rom, self.save = cart_type, rom, bytearray(save)
        self.out = bytearray()
        self.pending = None
        self.expect_data = None
        self.commands = []          # 受け取ったコマンド番号 (送ってよいコマンドだけかを確かめる)

    def name(self):
        return "rf-sim"

    def drop(self):
        self.out.clear()

    def close(self):
        pass

    def read(self, n, timeout):
        d = bytes(self.out[:n])
        del self.out[:n]
        return d

    def _res(self, a, b):
        self.out += struct.pack("<ii", a, b)

    def _mem(self, cmd, addr, size):
        if cmd == CMD_GBA_ROM:
            out = bytearray()
            for a in range(addr, addr + size, 2):
                out += self.rom[a:a + 2] if a < len(self.rom) else struct.pack("<H", (a // 2) & 0xFFFF)
            return bytes(out)
        if cmd == CMD_GBA_SRAM:
            return bytes(self.save[:size]).ljust(size, b"\xff")
        raise AssertionError(f"想定外の読み出しコマンド 0x{cmd:02X}")

    def write(self, data):
        data = bytes(data)
        if self.expect_data is not None:
            addr, size = self.expect_data
            self.expect_data = None
            assert len(data) == size
            self.save[addr:addr + size] = data
            self._res(0, 0)
            return
        cmd = struct.unpack_from("<I", data)[0]
        self.commands.append(cmd)
        if cmd in (4, 5):
            self._res(0, 0)
        elif cmd == 1:
            self._res(0, 4)
            self.out += struct.pack("<HH", 7, 2)
        elif cmd == 6:
            if self.pending is not None:
                self.out += self.pending
                self.pending = None
            self._res(0, 4)
            self.out += struct.pack("<I", self.cart)
        elif cmd == CMD_GBA_SRAM_WRITE:
            _, _, _, addr, size = struct.unpack_from("<IIIII", data)
            self.expect_data = (addr, size)
            self._res(0, 0)
        elif cmd in (CMD_GBA_ROM, CMD_GBA_SRAM):
            addr, size = struct.unpack_from("<II", data, 12)
            self.pending = self._mem(cmd, addr, size)
            self._res(0, size)
        else:
            raise AssertionError(f"想定外のコマンド 0x{cmd:02X}")
