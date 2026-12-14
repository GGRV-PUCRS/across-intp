# v2.1 transfer gate with the rebuilt guest llcocc (DECISIONS.md D31)

The S4 gate of `bench/iada/DECISIONS-sim-experiments.md` trains the three
classifier configurations on bare metal and Docker and tests them, without
retraining, on the KVM guest. For v2.1 the guest `llcocc` is the miss-ratio
proxy, which the analysis now rebuilds from `llcmr` (D31).

```bash
D=IntP-JSA-consolidated-data/final/01-tier-a-cross-deployment
python3 bench/iada/scripts/campaign-to-trainsets.py $D --variant v2.1 --out-root sets
Rscript bench/iada/scripts/eval-tiers.R sets sets/tier-eval.tsv 5 42 0 \
    s4-transfer-v21.tsv s4-confusion-v21.tsv
```

With `INTP_LLCOCC_RAW=1` on the first command, the two outputs are
byte-identical to `../sim-experiments-20260917-s16/s4-transfer-v21.tsv` and
`s4-confusion-v21.tsv`. The train sets (host) are the same either way; only
the guest test sets change.

| Configuration | Accuracy, archived proxy | Accuracy, rebuilt | v3.3 (S16) |
| --- | ---: | ---: | ---: |
| T1 | 0.644 | 0.619 | 0.508 |
| A | 0.489 | 0.449 | 0.426 |
| B | 0.879 | 0.883 | 0.780 |

R 4.3.3, e1071 1.7-17.
