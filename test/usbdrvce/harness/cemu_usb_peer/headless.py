"""Driver for CEmu's ``cemu-headless`` line protocol."""
from __future__ import annotations

import os
import re
import subprocess
import threading
import time
from typing import List, Optional


MARK_RE = re.compile(r"^(.*)\[mark (\S+)\]$")


class HeadlessError(RuntimeError):
    pass


class Headless:
    def __init__(self, binary: str, rom: Optional[str] = None, extra_args: Optional[List[str]] = None,
                 image: Optional[str] = None, seed: Optional[int] = None):
        """Start from a ROM, or from a saved state when ``image`` is given."""
        source = ["--image", image] if image else ["--rom", rom]
        env = dict(os.environ)
        if seed is not None:
            env["CEMU_SEED"] = str(seed)  # bus noise is otherwise seeded from the clock
        self.proc = subprocess.Popen(
            [binary] + source + (extra_args or []), env=env,
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            text=True, bufsize=1)
        self.stderr: List[str] = []
        self._marks = 0
        self._seen_mark = threading.Condition()
        self._stderr_thread = threading.Thread(target=self._pump_stderr, daemon=True)
        self._stderr_thread.start()
        ready = self.proc.stdout.readline()
        if not ready.startswith("CEMU_HEADLESS_READY"):
            raise HeadlessError(f"headless did not start: {ready!r} {''.join(self.stderr)}")

    def _pump_stderr(self) -> None:
        partial = ""
        for line in self.proc.stderr:
            line = partial + line.rstrip("\n")
            partial = ""
            m = MARK_RE.match(line)
            if m:
                # The calculator may be in the middle of a line when the mark is
                # written: keep that text and join it to what follows.
                partial = m.group(1)
                with self._seen_mark:
                    self._last_mark = m.group(2)
                    self._seen_mark.notify_all()
                continue
            self.stderr.append(line)

    def sync(self, timeout: float = 30.0) -> None:
        """Wait until every console line emitted so far has been read."""
        self._marks += 1
        token = str(self._marks)
        self.cmd(f"mark {token}")
        with self._seen_mark:
            if not self._seen_mark.wait_for(lambda: getattr(self, "_last_mark", None) == token,
                                            timeout):
                raise HeadlessError("console mark never arrived")

    def cmd(self, line: str, check: bool = True) -> str:
        self.proc.stdin.write(line + "\n")
        self.proc.stdin.flush()
        resp = self.proc.stdout.readline().rstrip("\n")
        if not resp:
            raise HeadlessError(f"no response to {line!r}; stderr tail: {self.stderr[-5:]}")
        if check and not resp.startswith("OK"):
            raise HeadlessError(f"{line!r} -> {resp}")
        return resp

    # -- helpers ------------------------------------------------------------
    def boot(self, ms: int = 3000) -> None:
        self.cmd(f"run {ms}")

    def send(self, *paths: str) -> None:
        for p in paths:
            self.cmd(f"send-file {os.path.abspath(p)}")

    def launch(self, name: str) -> None:
        self.cmd(f"launch-asm {name}")

    def run(self, ms: int) -> None:
        self.cmd(f"run {ms}")
        self.sync()

    def usb(self, selector: str, check: bool = True) -> str:
        return self.cmd(f"usb {selector}", check=check)

    def screen_hash(self) -> str:
        return self.cmd("screen-hash").split()[-1]

    def debug_lines(self) -> List[str]:
        """Calculator debug-console output (stderr minus emulator chatter)."""
        return [l for l in self.stderr if not l.startswith("[")]

    def wait_for(self, predicate, timeout_ms: int, step_ms: int = 50) -> bool:
        waited = 0
        while waited < timeout_ms:
            if predicate():
                return True
            self.run(step_ms)
            waited += step_ms
        return predicate()

    def close(self) -> None:
        if self.proc.poll() is None:
            try:
                self.cmd("quit", check=False)
            except (HeadlessError, BrokenPipeError):
                pass
            try:
                self.proc.wait(timeout=10)
            except subprocess.TimeoutExpired:
                self.proc.kill()
        time.sleep(0.05)

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()
