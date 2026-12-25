"""mbw and llcocc from resctrl, for V3.1.

The rules are those of the C variants (src/resctrl.c of v2.1, D45), in short:

- Whole host: what every control group counts. The count of a control group has
  that of its monitoring groups.
- A process: a monitoring group of its own, in each control group that has a
  thread of it, since the kernel lets a thread only into those of its own
  control group. In go the threads of the process and of all that it started.
- At each sample the threads are looked for again. A new one is born in the
  group of the one that started it. When one is found outside, what it did there
  is not in the counters, and the sample has no value.
- A thread that another IntP measures stays in the group of that one, and there
  is no value either.
- After the sample in which the last thread ends there is no value any more: 0 is
  what a process at rest reads (D49).

What cannot be measured is None, never 0.
"""

from __future__ import annotations

import contextlib
import fcntl
import os
import re
import stat
import sys
import time
from pathlib import Path

RESCTRL = Path("/sys/fs/resctrl")
PROC = Path("/proc")

# "intp_v2_rdt_<pid>_ns<PID namespace>", as in the C variants. An IntP that runs
# has its group locked, so the others leave that, and remove those without a
# lock.
PREFIX = "intp_v2_rdt_"
_GROUP_NAME = re.compile(PREFIX + r"(\d{1,9})(_ns\d+)?")


# What the tests replace, where there is no kernel behind the files.

def make_group(group: Path) -> None:
    group.mkdir(0o755)


def remove_group(group: Path) -> None:
    group.rmdir()


def move_thread(group: Path, tid: int) -> None:
    with (group / "tasks").open("w") as tasks:
        tasks.write(f"{tid}\n")


def _lock(directory: Path, how: int) -> int | None:
    """A descriptor that has the lock, or None when somebody else does."""
    fd = os.open(directory, os.O_RDONLY | os.O_DIRECTORY)
    try:
        fcntl.flock(fd, how | fcntl.LOCK_NB)
    except OSError as error:
        os.close(fd)
        if isinstance(error, BlockingIOError):
            return None
        raise
    return fd


@contextlib.contextmanager
def _groups_locked():
    """The lock with which the kernel documentation has programs look for groups
    and make them. Nobody needs it for long."""
    fd = None
    for _ in range(50):
        fd = _lock(RESCTRL, fcntl.LOCK_EX)
        if fd is not None:
            break
        time.sleep(0.001)
    if fd is None:
        raise BlockingIOError("another program has locked resctrl")
    try:
        yield
    finally:
        os.close(fd)


def _ids(group: Path) -> set[int]:
    return {int(tid) for tid in (group / "tasks").read_text().split()}


def _directories(parent: Path) -> list[Path]:
    try:
        return sorted(d for d in parent.iterdir() if d.is_dir())
    except OSError:
        return []


def _control_groups() -> list[Path]:
    """Those that can have monitoring groups. The default one is the last. The
    kernel takes all permissions from those of a pseudo-locked one."""
    def usable(group: Path) -> bool:
        try:
            mode = (group / "mon_groups").stat().st_mode
        except OSError:
            return False
        return stat.S_ISDIR(mode) and mode & 0o777 != 0

    return [g for g in _directories(RESCTRL) if usable(g)] + [RESCTRL]


def _runs(group: Path) -> bool | None:
    """Whether the IntP of a group runs, or None when it is not of an IntP."""
    m = _GROUP_NAME.fullmatch(group.name)
    if not m:
        return None
    if not m.group(2):  # through v0.2.8 there was no lock
        return (PROC / m.group(1)).exists()
    fd = _lock(group, fcntl.LOCK_SH)
    if fd is None:
        return True
    os.close(fd)
    return False


def _stat(tid: int) -> list[str]:
    """What /proc has of a thread, from its state on. Nothing when it is gone."""
    try:  # the kernel cuts a long name, also in the middle of a letter
        text = (PROC / str(tid) / "stat").read_text(errors="replace")
        return text.rpartition(")")[2].split()
    except OSError:
        return []


def _has_ended(tid: int) -> bool:
    """Also when nobody has waited for it yet."""
    return _stat(tid)[:1] in ([], ["Z"], ["X"])


def _started_at(pid: int) -> str:
    """When, in clock ticks since boot. "" when it is gone."""
    return "".join(_stat(pid)[19:20])


def _process_tree(roots: set[int]) -> set[int]:
    """The threads of these processes and of all that they started. Any thread
    stands for its process."""
    threads: set[int] = set()
    todo = list(roots)
    while todo:
        pid = todo.pop()
        if pid in threads:
            continue
        for task in _directories(PROC / str(pid) / "task"):
            threads.add(int(task.name))
            # It has ended meanwhile when this cannot be read.
            with contextlib.suppress(OSError):
                todo += [int(c) for c in (task / "children").read_text().split()]
    return threads


class ResctrlReader:
    """The memory traffic and the cache occupancy of a process, or with pid 0 of
    the whole host. group_name takes the place of the name above."""

    def __init__(self, pid: int = 0, group_name: str = ""):
        self.pid = pid
        self.available = (RESCTRL / "mon_data").is_dir()
        self._name = group_name or (
            f"{PREFIX}{os.getpid()}_ns{(PROC / 'self/ns/pid').stat().st_ino}")
        self._groups: dict[Path, int] = {}  # and the lock on each
        self._outside = False  # a thread could not join one
        self._started_at = _started_at(pid) if pid else ""
        self._ended = False
        self._told: set[str] = set()
        self._traffic: dict[Path, tuple[int, float]] | None = None

    def setup(self) -> None:
        if not self.available:
            return
        with contextlib.suppress(OSError), _groups_locked():
            for control in _control_groups():
                for group in _directories(control / "mon_groups"):
                    if _runs(group) is False:
                        remove_group(group)
        self._sync()
        self._traffic = self._read("mbm_total_bytes")
        self._see_end()

    def sample(self) -> tuple[float | None, int | None]:
        """Bytes per second of memory traffic since the last sample, and bytes in
        the cache now."""
        if not self.available or self._ended:
            return None, None
        whole = self._sync()
        held = self._read("llc_occupancy")
        before, self._traffic = self._traffic, self._read("mbm_total_bytes")
        self._see_end()
        if not whole:
            return None, None
        return (self._rate(before, self._traffic),
                sum(value for value, _ in held.values()) if held else None)

    def cleanup(self) -> None:
        """The threads go back to their control group."""
        for group, lock in self._groups.items():
            with contextlib.suppress(OSError):
                remove_group(group)
            os.close(lock)
        self._groups = {}

    @staticmethod
    def _rate(before, now) -> float | None:
        # Other counters than before: a control group has come or gone.
        if not before or not now or before.keys() != now.keys():
            return None
        rate = 0.0
        for counter, (value, at) in now.items():
            old, since = before[counter]
            if value < old:  # it has started over
                return None
            rate += (value - old) / (at - since)
        return rate

    def _read(self, event: str) -> dict[Path, tuple[int, float]] | None:
        """The counter of each L3 cache in each group, with the time. None when
        one cannot be read: the sum would be too low."""
        values = {}
        for group in self._groups if self.pid else _control_groups():
            for cache in _directories(group / "mon_data"):
                if not cache.name.startswith("mon_L3_"):
                    continue
                try:  # it can also be "Unavailable" or "Error"
                    values[cache] = (int((cache / event).read_text()),
                                     time.monotonic())
                except (OSError, ValueError):
                    return None
        return values or None

    def _inside(self) -> set[int]:
        """The threads in the groups."""
        return set().union(*map(_ids, self._groups))

    def _target(self, inside: set[int]) -> set[int]:
        """These, and what /proc has of the target next to them."""
        # Those that have lost their parent are still in the groups. Another
        # program can get the ID of the first process.
        first = {self.pid} if _started_at(self.pid) == self._started_at else set()
        return inside | _process_tree(first | inside)

    def _one_is_left(self) -> bool:
        threads, seen = self._inside(), None
        # One of them may have started another just before it ended.
        while threads != seen:
            if not all(map(_has_ended, threads)):
                return True
            threads, seen = self._target(self._inside()), threads
        return False

    def _see_end(self) -> None:
        """Say so when no thread of the process is left."""
        with contextlib.suppress(OSError):  # somebody has removed a group
            if self.pid and not self._one_is_left():
                self._ended = True
                print("warning: the target has ended, as far as IntP could follow "
                      "it; mbw and llcocc have no value any more", file=sys.stderr)

    def _sync(self) -> bool:
        """Put the threads of the process that are in none of its groups in one.
        False when one was outside since the last time, or still is."""
        if not self.pid:
            return True
        whole = not self._outside
        for _ in range(5):  # one can start others while IntP looks
            try:
                inside = self._inside()
                rest = self._target(inside) - inside
                if not rest and self._groups:
                    self._outside = False
                    return whole
                self._enrol(rest)
            except OSError as error:
                self._tell(error.strerror or str(error))
                self._outside = True
                return False
            whole = False
        self._tell("they start and end faster than IntP can look")
        self._outside = True
        return False

    def _enrol(self, threads: set[int]) -> None:
        with _groups_locked():
            controls = _control_groups()
            for control in controls:
                for group in _directories(control / "mon_groups"):
                    others: set[int] = set()
                    # The other IntP can end just now.
                    with contextlib.suppress(FileNotFoundError):
                        if group not in self._groups and _runs(group):
                            others = _ids(group)
                    if others & threads:
                        raise OSError(0, f"another IntP, {group.name}, has some")
            for control in controls:
                here = threads if control == RESCTRL else \
                    threads & _ids(control)
                threads = threads - here
                if not here and (self._groups or control != RESCTRL):
                    continue
                group = control / "mon_groups" / self._name
                if group not in self._groups:
                    make_group(group)
                    lock = _lock(group, fcntl.LOCK_EX)
                    if lock is None:
                        raise OSError(0, f"{group.name} is in use")
                    self._groups[group] = lock
                for tid in sorted(here):
                    # The thread has ended, most likely.
                    with contextlib.suppress(ProcessLookupError):
                        move_thread(group, tid)

    def _tell(self, why: str) -> None:
        if why not in self._told:
            print("warning: the threads of the target cannot be kept in a resctrl "
                  f"monitoring group ({why}); mbw and llcocc have no value until "
                  "they can", file=sys.stderr)
            self._told.add(why)
