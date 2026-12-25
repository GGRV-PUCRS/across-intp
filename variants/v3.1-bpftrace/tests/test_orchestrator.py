#!/usr/bin/env python3
"""The orchestrator without bpftrace and without resctrl: the CPU share, the
streams, and the monitoring groups on simulated files."""

import contextlib
import fcntl
import io
import os
import sys
import tempfile
import threading
import time
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "orchestrator"))

import aggregator  # noqa: E402
import detect  # noqa: E402
import resctrl_reader as rdt  # noqa: E402


class Case(unittest.TestCase):
    def replace(self, owner, name, value):
        patch = mock.patch.object(owner, name, value)
        patch.start()
        self.addCleanup(patch.stop)


class CpuShare(Case):
    def setUp(self):
        self.cpus = 4
        self.replace(aggregator.CpuShare, "_online", staticmethod(lambda: self.cpus))
        self.cpu = aggregator.CpuShare()

    def share(self, on_cpu_ms, ms=100):
        return self.cpu({"on_cpu_ns": on_cpu_ms * 1e6, "total_ns": ms * 1e6})

    def test_the_excess_of_a_tick_is_of_the_next_sample(self):
        self.assertEqual(self.share(100), 25)
        self.assertEqual(self.share(420), 100)
        self.assertEqual(self.share(180), 50)
        self.assertEqual(self.share(0), 0)

    def test_no_more_than_a_tick_of_each_cpu(self):
        self.assertEqual(self.share(800), 100)
        self.assertEqual(self.share(160), 50)

    def test_a_cpu_that_comes_or_goes(self):
        self.assertEqual(self.share(200), 50)
        self.cpus = 2
        self.assertIsNone(self.share(200))
        self.assertEqual(self.share(100), 50)


class Streams(unittest.TestCase):
    def test_every_record_counts_once(self):
        s = aggregator.Streams(("blk",))
        s.put("blk", {"total_ns": 10, "ops": 1})
        s.put("blk", {"total_ns": 12})
        self.assertEqual(s.take("blk", 0), {"total_ns": 22, "ops": 1})
        self.assertIsNone(s.take("blk", 0))

    def test_a_record_that_is_late(self):
        s = aggregator.Streams(("blk",))
        s.put("blk", {"total_ns": 10})
        s.take("blk", 0)
        threading.Timer(0.1, s.put, ("blk", {"total_ns": 11})).start()
        self.assertEqual(s.take("blk", time.monotonic() + 5), {"total_ns": 11})

    def test_nobody_waits_for_a_script_that_starts_or_has_ended(self):
        s = aggregator.Streams(("blk", "cpu"))
        s.put("cpu", {"total_ns": 10})
        s.take("cpu", 0)
        s.end("cpu")
        before = time.monotonic()
        self.assertIsNone(s.take("blk", before + 5))
        self.assertIsNone(s.take("cpu", before + 5))
        self.assertLess(time.monotonic() - before, 1)

    def test_what_was_not_measured(self):
        self.assertEqual(aggregator.cell(None), "--")
        self.assertEqual(aggregator.cell(0.4), "00")
        self.assertEqual(aggregator.cell(12.6), "13")
        self.assertEqual(aggregator.cell(250), "99")
        self.assertIsNone(aggregator.compute_llcmr({"total_ns": 1}))


class Detect(Case):
    def test_the_last_level_caches_of_all_sockets(self):
        with tempfile.TemporaryDirectory() as directory:
            cpus = Path(directory)
            for cpu, level, shared, size in (
                    (0, 2, "0,4", "2048K"), (0, 3, "0-1,4-5", "30720K"),
                    (1, 3, "0-1,4-5", "30720K"), (2, 3, "2-3,6-7", "30720K"),
                    (3, 2, "3", "64M")):
                cache = cpus / f"cpu{cpu}/cache/index{level}"
                cache.mkdir(parents=True)
                (cache / "level").write_text(f"{level}\n")
                (cache / "shared_cpu_list").write_text(f"{shared}\n")
                (cache / "size").write_text(f"{size}\n")
            self.assertEqual(detect.llc_size_bytes(cpus), 2 * 30720 * 1024)
            self.assertEqual(detect.llc_size_bytes(cpus / "none"), 0)


class Resctrl(Case):
    """The kernel behind the files: a thread is in one control group, and in at
    most one of its monitoring groups."""

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.root = Path(self.dir.name) / "rdt"
        self.proc = Path(self.dir.name) / "proc"
        self.replace(rdt, "RESCTRL", self.root)
        self.replace(rdt, "PROC", self.proc)
        for name in ("make_group", "remove_group", "move_thread"):
            self.replace(rdt, name, getattr(self, name))
        self.make_group(self.root, control=True)
        (self.proc / "self/ns").mkdir(parents=True)
        (self.proc / "self/ns/pid").touch()
        self.readers = []
        self.addCleanup(lambda: [r.cleanup() for r in self.readers])

    def make_group(self, group, control=False):
        group.mkdir()
        (group / "tasks").touch()
        for cache in ("mon_L3_00", "mon_L3_01"):
            (group / "mon_data" / cache).mkdir(parents=True)
            self.counts(group, 0, 0, cache)
        if control:
            (group / "mon_groups").mkdir()

    def remove_group(self, group):
        for path in sorted(group.rglob("*"), reverse=True):
            path.rmdir() if path.is_dir() else path.unlink()
        group.rmdir()

    def move_thread(self, group, tid):
        if not (self.proc / str(tid)).exists():
            raise ProcessLookupError(3, "No such process")
        for other in self.root.rglob("mon_groups/*/tasks"):
            other.write_text("".join(
                f"{t}\n" for t in other.read_text().split() if int(t) != tid))
        with (group / "tasks").open("a") as tasks:
            tasks.write(f"{tid}\n")

    def counts(self, group, traffic, held, cache="mon_L3_00"):
        (group / "mon_data" / cache / "mbm_total_bytes").write_text(f"{traffic}\n")
        (group / "mon_data" / cache / "llc_occupancy").write_text(f"{held}\n")

    def process(self, pid, *threads, parent=None):
        for tid in (pid, *threads):
            (self.proc / str(pid) / "task" / str(tid)).mkdir(parents=True)
            (self.proc / str(pid) / "task" / str(tid) / "children").touch()
            if tid != pid:
                (self.proc / str(tid)).symlink_to(str(pid))
        self.state(pid, "S")
        if parent:
            with (self.proc / str(parent) / "task" / str(parent) / "children").open("a") as f:
                f.write(f"{pid} ")

    def state(self, pid, state, start=5):
        # The kernel cuts a long name, here in the middle of an "ç".
        fields = [state, *["0"] * 18, str(start), "0"]
        (self.proc / str(pid) / "stat").write_bytes(
            f"{pid} (a) b".encode() + b"\xc3) " + f"{' '.join(fields)}\n".encode())

    def reader(self, *args):
        reader = rdt.ResctrlReader(*args)
        self.readers.append(reader)
        reader.setup()
        return reader

    def group(self, control=None):
        [group] = ((control or self.root) / "mon_groups").iterdir()
        return group

    def tasks(self, group):
        return {int(t) for t in (group / "tasks").read_text().split()}

    @contextlib.contextmanager
    def said(self, text):
        with contextlib.redirect_stderr(io.StringIO()) as err:
            yield
        self.assertIn(text, err.getvalue())

    def test_every_thread_of_every_process(self):
        self.process(10, 11, 12)
        self.process(20, 21, parent=10)
        r = self.reader(10)
        g = self.group()
        self.assertEqual(self.tasks(g), {10, 11, 12, 20, 21})
        self.counts(g, 10**9, 3000)
        self.counts(g, 0, 500, "mon_L3_01")
        traffic, held = r.sample()
        self.assertGreater(traffic, 0)
        self.assertEqual(held, 3500)
        r.cleanup()
        self.assertEqual(list((self.root / "mon_groups").iterdir()), [])

    def test_a_thread_that_was_outside(self):
        self.process(10)
        r = self.reader(10)
        self.assertNotEqual(r.sample(), (None, None))
        self.process(30, 31, parent=10)
        self.assertEqual(r.sample(), (None, None))
        self.assertEqual(self.tasks(self.group()), {10, 30, 31})
        self.assertNotEqual(r.sample(), (None, None))

    def test_a_child_whose_parent_has_ended(self):
        self.process(10)
        self.process(20, parent=10)
        r = self.reader(10)
        (self.proc / "10/task/10/children").write_text("")
        self.process(21, parent=20)
        self.assertEqual(r.sample(), (None, None))
        self.assertIn(21, self.tasks(self.group()))

    def test_a_target_that_ends(self):
        """It went on as 0, like one at rest."""
        self.process(10, 11)
        self.process(20, parent=10)
        r = self.reader(10)
        self.counts(self.group(), 0, 100)
        self.state(10, "Z")  # nobody has waited for it
        self.assertEqual(r.sample(), (0, 100))
        (self.proc / "20").rename(self.proc / "gone")
        with self.said("the target has ended"):
            self.assertEqual(r.sample(), (0, 100))
        with contextlib.redirect_stderr(io.StringIO()) as err:
            self.assertEqual(r.sample(), (None, None))
            self.state(10, "S")  # another program
            self.assertEqual(r.sample(), (None, None))
        self.assertEqual(err.getvalue(), "")

    def test_a_target_that_has_ended_before_the_first_sample(self):
        self.process(10)
        self.state(10, "Z")
        with self.said("the target has ended"):
            r = self.reader(10)
        self.assertEqual(r.sample(), (None, None))

    def test_a_thread_that_starts_another_one_and_ends(self):
        self.process(10)
        r = self.reader(10)
        has_ended = rdt._has_ended

        def look(tid):
            if tid == 10 and not (self.proc / "20").exists():
                self.state(10, "Z")
                self.process(20)
                self.move_thread(self.group(), 20)  # by birth
            return has_ended(tid)

        self.replace(rdt, "_has_ended", look)
        self.assertNotEqual(r.sample(), (None, None))
        self.assertNotEqual(r.sample(), (None, None))

    def test_another_program_with_the_id_of_the_target(self):
        self.process(10)
        self.process(20, parent=10)
        r = self.reader(10)
        self.state(10, "S", start=6)
        self.process(30, parent=10)
        (self.root / "mon_groups" / r._name / "tasks").write_text("20\n")
        self.assertNotEqual(r.sample(), (None, None))
        self.assertEqual(self.tasks(self.group()), {20})

    def test_a_target_in_two_control_groups(self):
        other = self.root / "half"
        self.make_group(other, control=True)
        self.process(10)
        self.process(20, parent=10)
        (other / "tasks").write_text("20\n")
        r = self.reader(10)
        self.assertEqual(self.tasks(self.group()), {10})
        self.assertEqual(self.tasks(self.group(other)), {20})
        self.counts(self.group(), 0, 100)
        self.counts(self.group(other), 0, 40)
        self.assertEqual(r.sample()[1], 140)

    def test_the_whole_host_has_every_control_group(self):
        self.make_group(self.root / "half", control=True)
        r = self.reader()
        self.assertEqual(r.sample(), (0, 0))
        self.counts(self.root, 0, 100)
        self.counts(self.root / "half", 10**9, 40)
        traffic, held = r.sample()
        self.assertGreater(traffic, 0)
        self.assertEqual(held, 140)
        self.assertEqual(list((self.root / "mon_groups").iterdir()), [])

    def test_threads_of_another_intp(self):
        self.process(10, 11)
        other = self.root / "mon_groups/intp_v2_rdt_77_ns1"
        self.make_group(other)
        (other / "tasks").write_text("11\n")
        lock = rdt._lock(other, fcntl.LOCK_EX)
        with self.said("another IntP, intp_v2_rdt_77_ns1, has some"):
            r = self.reader(10)
        self.assertEqual(self.tasks(other), {11})
        self.assertEqual(r.sample(), (None, None))
        os.close(lock)
        self.assertEqual(r.sample(), (None, None))
        self.assertEqual(self.tasks(other), set())
        self.assertNotEqual(r.sample(), (None, None))

    def test_groups_that_an_ended_intp_left(self):
        for name in ("intp_v2_rdt_77_ns1", "intp_v2_rdt_78", "other"):
            self.make_group(self.root / "mon_groups" / name)
        self.reader()
        self.assertEqual([g.name for g in (self.root / "mon_groups").iterdir()],
                         ["other"])

    def test_a_counter_that_cannot_be_read(self):
        r = self.reader()
        r.sample()
        self.counts(self.root, "Unavailable", 100)
        self.assertEqual(r.sample(), (None, 100))
        self.counts(self.root, 500, 100)
        self.assertEqual(r.sample(), (None, 100))
        self.counts(self.root, 400, 100)  # it has started over
        self.assertEqual(r.sample(), (None, 100))
        self.counts(self.root, 900, 100)
        self.assertGreater(r.sample()[0], 0)


if __name__ == "__main__":
    unittest.main()
