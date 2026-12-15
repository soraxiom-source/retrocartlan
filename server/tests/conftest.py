import sys
import time
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))

from server.config import Config  # noqa: E402
from server.devices.mock import MockCart, MockReader, synth_rom  # noqa: E402
from server.service import CartService  # noqa: E402


def wait_job(svc, job, timeout=10):
    t = time.time() + timeout
    while job.state == "running" and time.time() < t:
        time.sleep(0.01)
    return job


@pytest.fixture
def env(tmp_path):
    cfg = Config(tmp_path, {"auth": {"required": True}, "lease_timeout": 30, "catalog": False})
    dev = MockReader(slots=2)
    svc = CartService(cfg, dev)
    return cfg, dev, svc


def gba_cart(save=None, title="RCLAN TEST", seed=1):
    return MockCart("GBA", synth_rom("GBA", title=title, seed=seed), save=save if save is not None else b"\x11" * 0x8000)
