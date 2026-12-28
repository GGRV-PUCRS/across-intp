"""bench/v0-stall-monitor.sh: the new lines of the kernel log, without a process for
each line (DECISIONS.md D55)."""
from __future__ import annotations

import os
import re
import subprocess
from pathlib import Path

MONITOR = Path(__file__).resolve().parents[2] / "bench" / "v0-stall-monitor.sh"
LOG = """\
2026-05-21T16:29:57,900000+00:00 old
    the rest of an old message
2026-05-21T16:29:58,000001+00:00 new, in the second of the limit
    the rest of a new message
2026-05-21T16:30:07,250000+00:00 new
"""


def test_new_lines_of_the_log_take_one_date(tmp_path):
    function = re.search(r"^dmesg_since_epoch\(\) \{.*?^\}", MONITOR.read_text(), re.M | re.S).group()
    (tmp_path / "log").write_text(LOG)
    for name, body in (("dmesg", f'cat "{tmp_path}/log"'),
                       ("date", f'echo call >>"{tmp_path}/dates"\nPATH="$OTHERS" exec date "$@"')):
        (tmp_path / name).write_text(f"#!/bin/sh\n{body}\n")
        (tmp_path / name).chmod(0o755)
    env = {**os.environ, "TZ": "UTC", "OTHERS": os.environ["PATH"], "PATH": f"{tmp_path}:{os.environ['PATH']}"}
    out = subprocess.run(["bash", "-c", f"{function}\ndmesg_since_epoch 1779380998"], env=env,
                         check=True, capture_output=True, text=True).stdout
    assert out == "".join(LOG.splitlines(keepends=True)[2:])
    assert (tmp_path / "dates").read_text() == "call\n"
