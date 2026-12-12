# uncore_imc sysfs fixtures

Fake `/sys/devices/uncore_imc_0` trees for `tests/test-perfev-alias.c`
(IMC CAS_COUNT encoding from the kernel's sysfs aliases, DESIGN.md
mbw section). Alias values follow Linux 6.8
`arch/x86/events/intel/uncore_snbep.c`. Each directory holds `format/`,
`events/`, `type` and `cpumask` as the kernel lays them out; only the
files the alias resolver reads are present.

- `skx/` — SNB-EP through Skylake-SP (DDR4): `cas_count_read` =
  `event=0x04,umask=0x03`, `cas_count_write` = `event=0x04,umask=0x0c`,
  scale `6.103515625e-5` MiB (64 B per count).
- `icx/` — Ice Lake-SP / Snow Ridge: `event=0x04,umask=0x0f` and
  `event=0x04,umask=0x30`, same scale.
- `spr/` — Sapphire Rapids encoding (DDR5), captured on an Emerald Rapids
  Xeon Silver 4514Y (same uncore driver), kernel 7.3.8:
  `event=0x05,umask=0xcf` and `event=0x05,umask=0xf0`, same scale,
  `format/umask` = `config:8-15,32-55`.
- `gnr/` — Granite Rapids / Sierra Forest (Linux 6.8+): no
  `cas_count_read`/`cas_count_write`; `cas_count_{read,write}_sch0`
  (event 0x05) and `_sch1` (event 0x06), umask 0xcf/0xf0, SPR format.
- `sch-half/` — the `_sch0` aliases without `_sch1`.
- `unknown-scheme/` — a `cas_count*` alias of no known naming scheme.
- `missing/` — no `events/` directory (older kernels, client parts).
- `malformed/` — a garbage value, a field with no `format/` entry, a
  `?` placeholder, a value wider than its field, an empty field name, a
  reversed bit range, a `config3` field, a doubled `0x` prefix, a
  value past 64 bits and a negative value.
- `half/` — `cas_count_read` without `cas_count_write`.
- `scale-mismatch/` — read and write scales that disagree.
- `edge/` — a multi-range `umask`, a bare flag term, decimal values, a
  `config1` field, raw `config=`/`config2=` terms, and scale/unit
  variants.
