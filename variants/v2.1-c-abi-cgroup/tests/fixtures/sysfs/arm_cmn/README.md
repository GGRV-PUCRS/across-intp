# arm_cmn sysfs fixtures

Fake PMU directories of the ARM CMN mesh for
`tests/unit/test_perfev_alias.c`, after Linux 6.8
`drivers/perf/arm-cmn.c`. Only the files that the alias resolver reads are
present.

- `hnf/` — a mesh whose home nodes are of the type HN-F.
- `hns/` — one whose home nodes are of the type HN-S: other events, so
  `intp` does not use it.
