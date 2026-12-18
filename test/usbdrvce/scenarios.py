"""usbdrvce runtime test scenarios: a calculator program plus a USB peer.

``xfail`` maps a test id to the audit item it demonstrates. Those tests show a
known bug or doc mismatch on master. A fix removes its entry, and the test
then has to pass.
"""
from __future__ import annotations

from dataclasses import dataclass, field
from typing import Callable, Dict, List, Optional

from cemu_usb_peer.device import LoopbackDevice


@dataclass
class Scenario:
    name: str
    program: str
    factory: Optional[Callable[[], object]] = None
    plug_at_start: bool = False
    plug_delay_ms: int = 300
    timeout_ms: int = 20000
    slice_ms: int = 20
    expected: List[str] = field(default_factory=list)
    xfail: Dict[str, str] = field(default_factory=dict)
    post_check: Optional[Callable] = None
    seed: Optional[int] = None  # override the runner's CEMU_SEED

    def on_request(self, ctx, word: str, arg: str) -> None:
        handler = REQUESTS.get(word)
        if handler is None:
            raise RuntimeError(f"{self.name}: unknown request {word!r}")
        handler(ctx, arg)


def _plug(ctx, arg):
    ctx.plug()


def _unplug(ctx, arg):
    ctx.unplug()


def _replug(ctx, arg):
    ctx.unplug()
    ctx.h.run(20)
    ctx.plug()


REQUESTS = {"plug": _plug, "unplug": _unplug, "replug": _replug}


ALL: List[Scenario] = [
    Scenario(
        name="stale",
        program="stale",
        expected=["stale.no_fifo_events_unplugged", "stale.survived"],
        xfail={"stale.no_fifo_events_unplugged": "B9"},
    ),
    Scenario(
        name="init",
        program="init",
        expected=["init.returns_success", "init.role_changed_during_init", "init.ms_to_cycles",
                  "init.cycle_counter_advances", "init.counter_rate", "init.handle_events_idle",
                  "init.system_after_cleanup", "init.reinit", "init.null_callback",
                  "init.timer3_interrupt_is_system_error", "init.handle_events_after_cleanup_is_system",
                  "init.timer3_handle_events_is_system_error"],
        xfail={
            "init.handle_events_after_cleanup_is_system": "D29",
            "init.timer3_handle_events_is_system_error": "D29",
        },
    ),
    Scenario(
        name="enum",
        program="enum",
        factory=lambda: LoopbackDevice(),
        timeout_ms=120000,
        expected=["enum.enabled", "enum.address_assigned", "enum.speed_full",
                  "enum.root_hub_parent", "enum.reset_is_async", "enum.disable_root_child",
                  "enum.disabled_event", "enum.address_zero_after_disable",
                  "enum.replug_140_times"],
        xfail={
            "enum.reset_is_async": "D10",
            "enum.address_zero_after_disable": "D9",
            "enum.replug_140_times": "B1",
        },
    ),
]
