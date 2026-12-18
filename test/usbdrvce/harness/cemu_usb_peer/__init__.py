"""Scriptable USB peers for CEmu's ``bridge`` backend.

The emulator forwards every USB event to a peer over TCP (see CEmu
``core/usb/bridge.md``). This package decodes those events, lets a Python
model answer them, and drives ``cemu-headless`` so tests can observe what
usbdrvce does on the emulated hardware.
"""
from .protocol import Event, EventType, Speed, TransferType, TransferStatus, TimerMode
from .server import BridgeServer
from .headless import Headless

__all__ = [
    "Event", "EventType", "Speed", "TransferType", "TransferStatus", "TimerMode",
    "BridgeServer", "Headless",
]
