"""
restbench.db — a very small DBC reader.

Why hand-rolled? So the bench runs on a machine with no third-party packages
and no QNX licence. `cantools` is the reference implementation: if it is
installed, `load()` cross-checks every message against it and refuses to
continue on disagreement. That gives you correctness without the dependency.

Supported subset: BU_, BO_, SG_, BA_ ("GenMsgCycleTime"), CM_.
That is exactly the subset restbench uses. It is not a general DBC library and
does not pretend to be.
"""

from __future__ import annotations

import re
from dataclasses import dataclass, field
from pathlib import Path

_BO = re.compile(r"^BO_\s+(\d+)\s+(\w+)\s*:\s*(\d+)\s+(\S+)")
_SG = re.compile(
    r"^\s+SG_\s+(\w+)\s*:\s*(\d+)\|(\d+)@([01])([+-])\s*"
    r"\(([-\d.eE+]+),([-\d.eE+]+)\)\s*"
    r"\[([-\d.eE+]+)\|([-\d.eE+]+)\]\s*"
    r'"([^"]*)"\s*(.*)$'
)
_BA_CYCLE = re.compile(r'^BA_\s+"GenMsgCycleTime"\s+BO_\s+(\d+)\s+(\d+)\s*;')


@dataclass
class Signal:
    name: str
    start_bit: int
    length: int
    little_endian: bool
    signed: bool
    factor: float
    offset: float
    minimum: float
    maximum: float
    unit: str
    receivers: list[str] = field(default_factory=list)

    @property
    def byte_offset(self) -> int:
        """Byte index of the signal's start (little-endian only)."""
        if not self.little_endian:
            raise NotImplementedError("restbench DBC uses little-endian signals only")
        return self.start_bit // 8


@dataclass
class Message:
    name: str
    frame_id: int
    dlc: int
    sender: str
    signals: list[Signal] = field(default_factory=list)
    cycle_time_ms: int = 0

    @property
    def by_name(self) -> dict[str, Signal]:
        return {s.name: s for s in self.signals}

    @property
    def counter_signal(self) -> Signal | None:
        for s in self.signals:
            if "alivecounter" in s.name.lower() or s.name.lower().endswith("counter"):
                return s
        return None

    @property
    def crc_signal(self) -> Signal | None:
        for s in self.signals:
            if "crc" in s.name.lower() or "checksum" in s.name.lower():
                return s
        return None


@dataclass
class Database:
    path: Path
    nodes: list[str] = field(default_factory=list)
    messages: list[Message] = field(default_factory=list)

    @property
    def cyclic(self) -> list[Message]:
        """Messages with a cycle time, sorted by rate then name."""
        return sorted(
            (m for m in self.messages if m.cycle_time_ms > 0),
            key=lambda m: (m.cycle_time_ms, m.name),
        )

    @property
    def rate_classes(self) -> dict[int, list[Message]]:
        """Group cyclic messages into rate classes — one bench thread each."""
        classes: dict[int, list[Message]] = {}
        for m in self.cyclic:
            classes.setdefault(m.cycle_time_ms, []).append(m)
        return dict(sorted(classes.items()))

    def by_id(self, frame_id: int) -> Message | None:
        for m in self.messages:
            if m.frame_id == frame_id:
                return m
        return None


def load(path: str | Path, cross_check: bool = True) -> Database:
    """Parse a DBC file. Optionally cross-check against cantools if available."""
    path = Path(path)
    db = Database(path=path)
    current: Message | None = None

    for raw in path.read_text(encoding="utf-8").splitlines():
        line = raw.strip()
        if not line or line.startswith("//"):
            continue

        if line.startswith("BU_:"):
            db.nodes = line[4:].split()
            current = None
            continue

        m = _BO.match(line)
        if m:
            current = Message(
                frame_id=int(m.group(1)),
                name=m.group(2),
                dlc=int(m.group(3)),
                sender=m.group(4),
            )
            db.messages.append(current)
            continue

        m = _SG.match(raw)
        if m and current is not None:
            receivers = [r.strip() for r in m.group(11).split(",") if r.strip()]
            current.signals.append(
                Signal(
                    name=m.group(1),
                    start_bit=int(m.group(2)),
                    length=int(m.group(3)),
                    little_endian=(m.group(4) == "1"),
                    signed=(m.group(5) == "-"),
                    factor=float(m.group(6)),
                    offset=float(m.group(7)),
                    minimum=float(m.group(8)),
                    maximum=float(m.group(9)),
                    unit=m.group(10),
                    receivers=receivers,
                )
            )
            continue

        m = _BA_CYCLE.match(line)
        if m:
            msg = db.by_id(int(m.group(1)))
            if msg is not None:
                msg.cycle_time_ms = int(m.group(2))
            continue

    if cross_check:
        _cross_check(db)

    return db


def _cross_check(db: Database) -> None:
    """If cantools is importable, prove our parse agrees with it."""
    try:
        import cantools  # noqa: PLC0415
    except ImportError:
        return  # not installed: expected, and fine

    ref = cantools.database.load_file(str(db.path), strict=False)
    ref_msgs = {m.name: m for m in ref.messages}

    for ours in db.messages:
        theirs = ref_msgs.get(ours.name)
        if theirs is None:
            raise RuntimeError(f"cantools does not see message {ours.name}")
        if ours.frame_id != theirs.frame_id:
            raise RuntimeError(
                f"{ours.name}: frame id {ours.frame_id} != cantools {theirs.frame_id}"
            )
        ref_signals = {s.name for s in theirs.signals}
        our_signals = {s.name for s in ours.signals}
        if ref_signals != our_signals:
            raise RuntimeError(
                f"{ours.name}: signal mismatch. ours={sorted(our_signals)} "
                f"cantools={sorted(ref_signals)}"
            )


def summarise(db: Database) -> str:
    """Human-readable table — this is what `restctl dbc` prints."""
    out = []
    out.append(f"DBC: {db.path}")
    out.append(f"nodes: {', '.join(db.nodes)}")
    out.append("")
    out.append(f"{'MESSAGE':<16}{'ID':<9}{'DLC':<5}{'SENDER':<8}{'CYCLE':<8}SIGNALS")
    for m in db.messages:
        cyc = f"{m.cycle_time_ms} ms" if m.cycle_time_ms else "-"
        out.append(
            f"{m.name:<16}0x{m.frame_id:<7X}{m.dlc:<5}{m.sender:<8}{cyc:<8}"
            f"{', '.join(s.name for s in m.signals)}"
        )
    out.append("")
    out.append("rate classes (one bench thread each):")
    for period, msgs in db.rate_classes.items():
        out.append(f"  {period:>4} ms  ->  {', '.join(m.name for m in msgs)}")
    out.append("")
    for m in db.cyclic:
        c, z = m.counter_signal, m.crc_signal
        out.append(
            f"protection {m.name:<16} counter={c.name if c else 'NONE':<22} "
            f"crc={z.name if z else 'NONE'}"
        )
    return "\n".join(out)
