# Sweep dimensions

What `geopmopt` can search, and how to say it. Transcribed from
`geopmdpy/geopmdpy/grid.py` and verified against a live system.

## Always check the target first

Bounds are discovered from the platform, so the same command behaves
differently on different machines:

```bash
geopmopt --list-controls
```

Real output from a two-socket Skylake Xeon:

```
CONTROL       DOMAIN    UNITS   MIN           MAX           STEP
cpu-freq      cpu       Hz      1e+09         2.4e+09       1e+08
uncore-freq   package   Hz      1e+09         2.4e+09       1e+08
cpu-power     package   W       73            150           1
gpu-freq      n/a       Hz      n/a           n/a           n/a
gpu-power     n/a       W       200           n/a           1
board-power   n/a       W       200           6000          1
prefetch      cpu       level   0             4             1
```

**A dimension is usable only when its DOMAIN is not `n/a` *and* its bounds are
numerically sane (`max > 0`, `min <= max`, `step > 0`).** Bounds alone are not
sufficient: `board-power` above shows a plausible-looking `200 … 6000` range
while being entirely unavailable, because those numbers are hardcoded defaults
that are printed whether or not the control exists. A resolved domain is not
sufficient either — `uncore-freq` can report a real domain beside an `n/a`
bound, described under
[Where the bounds come from](#where-the-bounds-come-from). On this
host only `cpu-freq`, `uncore-freq`, `cpu-power`, and `prefetch` can actually
be swept.

The `cpu-freq` MAX above is `2.4e+09`, the **sticker (base) frequency**, not the
`3.7e+09` turbo maximum this part can reach. Current `geopmopt` reports and
sweeps to the sticker by default; see
[Frequencies above the sticker](#frequencies-above-the-sticker-are-not-guaranteed).

The `uncore-freq` MIN above is the core minimum. Current `geopmopt` reads it
from `UNCORE::INITIAL_MIN_FREQ_KHZ` (`8e+08` on a Granite Rapids node); see
[Where the bounds come from](#where-the-bounds-come-from).

Never assume a dimension exists. Run `--list-controls` on the machine that will
run the campaign.

## Grammar

```
--sweep CONTROL[@DOMAIN][=MIN:MAX:STEP]
```

Repeatable; each occurrence adds a dimension to the search space.

| Part | Default | Notes |
|---|---|---|
| `CONTROL` | required | One of the names below |
| `@DOMAIN` | the control's native domain | `board`, `package`, `cpu`, ... |
| `=MIN:MAX:STEP` | auto-detected from the platform | Slice semantics, see below |

### Dimension names

Each has a short alias and a longer spelling; both work.

| Alias | Long form | Underlying control | Units |
|---|---|---|---|
| `cpu-freq` | `cpu-frequency` | `CPU_FREQUENCY_MAX_CONTROL` | frequency |
| `uncore-freq` | `cpu-uncore-frequency` | `CPU_UNCORE_FREQUENCY_MAX_CONTROL` | frequency |
| `cpu-power` | — | `POWERCAP::CPU_POWER_LIMIT` | power |
| `gpu-freq` | `gpu-frequency` | `GPU_CORE_FREQUENCY_MAX_CONTROL` | frequency |
| `gpu-power` | — | `GPU_POWER_LIMIT_CONTROL` | power |
| `board-power` | — | `BOARD_POWER_LIMIT_CONTROL` | power |
| `prefetch` | `prefetch-disable` | MSR prefetcher-disable bits | level |

An unknown name is rejected immediately:

```
Error: unknown control 'not-a-dim'; see --list-controls
```

### Units

Suffixes are case-insensitive. A bare number is taken to be in the raw unit
(Hz, W), so `3000000000` and `3GHz` are the same.

| Category | Accepted suffixes |
|---|---|
| frequency | `Hz`, `kHz`, `MHz`, `GHz` |
| power | `W`, `kW` |
| level | none allowed |

```
Error: unrecognized unit 'Watts'; use one of Hz, kHz, MHz, GHz
Error: unit 'Hz' is not allowed for a level control
```

### Range overrides use slice semantics

Any field may be omitted, but **at least one `:` must be present** — a lone
value is rejected as ambiguous rather than guessed at.

| Spec | Meaning |
|---|---|
| `cpu-freq=1.2GHz:3GHz:100MHz` | all three |
| `cpu-freq=1.2GHz:3GHz` | bounds only, auto step |
| `cpu-freq=::200MHz` | step only, auto bounds |
| `cpu-freq=1.2GHz::` | minimum only |
| `cpu-freq=2GHz` | **rejected** |

```
Error: invalid range '2GHz'; expected MIN:MAX[:STEP] with ':' separators
Error: min exceeds max in '3GHz:1GHz'
Error: step in '1GHz:3GHz:0' must be positive
```

## Where the bounds come from

Auto-detection reads platform signals. If a signal is unavailable — commonly
because it is not in the user's access list — that field renders `n/a` and the
dimension becomes unusable.

| Dimension | Min | Max | Step |
|---|---|---|---|
| `cpu-freq` | `CPU_FREQUENCY_MIN_AVAIL` | `CPU_FREQUENCY_STICKER` | `CPU_FREQUENCY_STEP` |
| `uncore-freq` | `UNCORE::INITIAL_MIN_FREQ_KHZ` | current `CPU_UNCORE_FREQUENCY_MAX_CONTROL` | `CPU_FREQUENCY_STEP` |
| `cpu-power` | `CPU_POWER_MIN_AVAIL` | `CPU_POWER_LIMIT_DEFAULT` | 1 W |
| `gpu-power` | `LEVELZERO::GPU_POWER_LIMIT_MIN_AVAIL` | `LEVELZERO::GPU_POWER_LIMIT_DEFAULT` | 1 W |
| `board-power` | 200 W (hardcoded) | 6000 W (hardcoded) | 1 W |
| `prefetch` | 0 | 4 | 1 |

A default for `cpu-freq`, `uncore-freq`, or `gpu-freq` is read at the instances
of its signal's domain, such as packages or GPUs, that belong to the swept
domain: every instance for `@board`, and only its own GPU for each dimension of
`gpu-freq@gpu`. It is the value that is valid on all of them: the highest
minimum, the lowest maximum, and the highest step. `--list-controls` shows the
values that are valid on every instance. A default has no fallback; in
particular `uncore-freq`'s minimum is the uncore's own hardware minimum, not the
core minimum. If the signal is unavailable at an instance (the installed
libgeopmd does not provide it, or it is not granted) or reads 0 or NaN there,
`--list-controls` prints the value as `n/a` and a sweep without an explicit
value fails with an error that names the signal and the instance, and the
`geopmread` command that reads it. Give the value explicitly
(`--sweep uncore-freq=MIN:MAX`) to sweep anyway; the range is then checked
against the hardware limits that can be read.

Three consequences worth knowing:

- `cpu-freq`'s maximum is the **sticker (base/nominal) frequency**, not the
  turbo maximum. The sweep therefore stays in the range the hardware honours by
  default; see [Frequencies above the sticker](#frequencies-above-the-sticker-are-not-guaranteed).
- `cpu-power`'s maximum is the **default power limit**, not a hardware
  ceiling, so the sweep explores at or below nominal rather than above it.
- `uncore-freq`'s maximum is read from the control's *current* value, so a
  previously lowered uncore limit narrows the search space. Check with
  `geopmread CPU_UNCORE_FREQUENCY_MAX_CONTROL package 0` if the range looks
  small — and note the reading can be exactly `0` rather than merely small,
  which makes the maximum unusable: `--list-controls` prints it as `n/a`, and
  `geopmgrid --sweep uncore-freq@board` fails, without needing a workload, with
  an error that names the signal, the package, and its reading of 0. A hard zero
  is a plausible reading on
  hardware that has never had its uncore limit explicitly set, not necessarily
  a sign that a prior GEOPM user lowered it — flag it to a system administrator
  as a possible firmware/BIOS default rather than assuming it is recoverable
  client-side. Writing a sane value inside a session
  (`geopmwrite`/`geopmsession --control-config`) gives that one investigation a
  real range to test with, but does not persist past the session, so it does
  not fix the machine for a later campaign.

If a dimension shows `n/a` but the hardware exists, suspect the access list
before the hardware: see the bounds-signals table in
[access-lists.md](../../geopm-install/references/access-lists.md).

## Domains

Omitting `@DOMAIN` uses the control's native domain, which is what
`--list-controls` prints. Choosing a coarser domain sets every instance
together and keeps the search space small:

```bash
geopmopt --sweep cpu-freq@board      # one knob for the whole machine
geopmopt --sweep cpu-freq@package    # one knob per socket
geopmopt --sweep cpu-freq            # native: per-CPU on this host
```

Prefer `@board` unless the workload is deliberately asymmetric across sockets.
A per-package sweep on a two-socket machine doubles the dimensionality for a
result that is usually the same on both sockets.

An empty domain is rejected:

```
Error: empty domain in --sweep 'cpu-freq@'
```

## The prefetch dimension

`prefetch` is not a frequency or a power cap: it is an integer level from 0 to
4 that progressively disables hardware prefetchers, in this order:

1. `DCU_HW_PREFETCHER_DISABLE`
2. `L2_HW_PREFETCHER_DISABLE`
3. `DCU_IP_PREFETCHER_DISABLE`
4. `L2_ADJACENT_PREFETCHER_DISABLE`

Level 0 leaves all enabled; level 4 disables all four. Worth including for
memory-bound workloads where prefetching wastes bandwidth, and worth omitting
otherwise, since it rarely helps compute-bound codes and costs trials.

Three consequences that are easy to get wrong:

- **Every level writes all four controls.** Level N sets the first N disable
  bits and *explicitly clears* the rest, so all four
  `MSR::MISC_FEATURE_CONTROL:*_PREFETCHER_DISABLE` controls must be granted
  together. A partial grant is not a partial sweep; it is a campaign that
  fails on the first ungranted bit.
- **Level 0 is not identical to not sweeping prefetch.** Level 0 actively
  writes four zeros; leaving the dimension out writes nothing and inherits
  whatever the BIOS or a previous session left set. The two coincide on a
  machine at its BIOS default, which is the normal case, but not on one whose
  prefetchers were already disabled.
- **The helper scripts do not constrain it, and it is not a default
  dimension.** Neither `geopm-check-workload.sh --dimension` nor
  `geopm-sensitivity.sh --dimension` accepts `prefetch`, so a campaign that
  sweeps it has no baseline reference and no sensitivity screening. Sweep it
  only as a deliberate opt-in, and report its share of any improvement as
  unverified.

It is not documented in the `geopmopt` man page; the behavior above is read
from `grid.py`.

## The uncore dimension pins rather than caps

Sweeping `uncore-freq` writes **both** the maximum and the minimum control to
the same value, fixing the uncore at one frequency:

```
CPU_UNCORE_FREQUENCY_MAX_CONTROL board 0 1300000000.0
CPU_UNCORE_FREQUENCY_MIN_CONTROL board 0 1300000000.0
```

This follows from `get_config()` in `grid.py`, which mirrors any `*_MAX_*`
control onto the matching `*_MIN_*` control when one exists.
`CPU_FREQUENCY_MIN_CONTROL` is explicitly excluded, so `cpu-freq` caps normally
and only `uncore-freq` and `gpu-freq` pin.

Two consequences:

- **The access list needs both controls.** Granting only
  `CPU_UNCORE_FREQUENCY_MAX_CONTROL` lets the readiness gate pass and then fails
  the campaign partway with a permission error. Request
  `CPU_UNCORE_FREQUENCY_MIN_CONTROL` alongside it, and
  `GPU_CORE_FREQUENCY_MIN_CONTROL` for `gpu-freq`.
- **Pinning can be worse than the default.** Normally the uncore scales
  dynamically with demand. Fixing it removes that adaptation, so a swept
  configuration can lose to doing nothing even at a frequency that looked good
  during the campaign. Verify the recommendation against the baseline; see
  [interpreting-results.md](interpreting-results.md) for a measured case where
  the "optimized" setting was 11% slower.

## Frequencies above the sticker are not guaranteed

Current `geopmopt` defaults the `cpu-freq` upper bound to
`CPU_FREQUENCY_STICKER` and forces the performance governor while sweeping, so
by default the sweep stays where requests are honoured and you do not cap it by
hand. This section explains why that default exists and what changes if a user
opts into the turbo range.

`CPU_FREQUENCY_MAX_AVAIL` reports the turbo maximum, but **above
`CPU_FREQUENCY_STICKER` a requested frequency is only an upper bound**. What the
hardware actually delivers is set by power, thermal, and core-count limits, so
several distinct requests can produce the same operating point.

Measured on a Xeon Gold 6148 (sticker 2.4 GHz, max avail 3.7 GHz) under a
40-core load:

| Requested | Achieved |
|---|---|
| 3.7 GHz | 2.72 GHz |
| 3.3 GHz | 2.73 GHz |
| 2.4 GHz | 2.46 GHz |
| 2.0 GHz | 2.23 GHz |

The top two requests are the same operating point. On the default 100 MHz grid
that would make roughly ten of the twenty-eight turbo-range `cpu-freq` points
indistinguishable, which is exactly why the default bound is the sticker.

To study the turbo range, the user must **explicitly** override the bound, and
you should warn that the result may not reproduce:

```bash
geopmread CPU_FREQUENCY_STICKER package 0        # confirm the landmark
--sweep cpu-freq@board=1e+09:3.7e+09:1e+08        # user opted into turbo
```

Also note the performance governor. `CPU_FREQUENCY_MAX_CONTROL` is only a cap:
under `powersave`, `schedutil`, or another scaling governor the core can still
run below the request. `geopmopt` prepends
`CPU_FREQUENCY_GOVERNOR_CONTROL=performance` whenever `cpu-freq` is swept so the
requested frequency sticks; the sensitivity probe applies the same governor
while it measures.

The turbo headroom depends on load: the same machine running 20 cores on one
socket had 15% headroom where 40 cores across two sockets had 9%. Measure rather
than assume, with
[geopm-sensitivity.sh](../scripts/geopm-sensitivity.sh), which reports achieved
versus requested frequency and warns when the dead zone is large.

## Choosing dimensions

Each added dimension multiplies the space the optimizer must explore, so the
trial budget has to grow with it — see
[campaign-design.md](campaign-design.md).

Start with:

| Workload | First choice | Then |
|---|---|---|
| CPU-bound | `cpu-freq@board` | add `uncore-freq@board` |
| Memory-bound | `uncore-freq@board` | add `cpu-freq@board` |
| Power-limited | `cpu-power@board` | add `cpu-freq@board` |
| GPU-bound | `gpu-freq@board` | add `gpu-power@board` |

**The default dimensions are `cpu-freq`, `uncore-freq`, and `cpu-power`** (plus
the GPU pair on GPU platforms). `prefetch` is deliberately *not* among them
even where the platform supports it: the baseline and sensitivity helpers
cannot constrain it, so a campaign including it has no reference point and no
sensitivity screening. Add it only when a user explicitly asks to study
prefetching, and report its contribution as unverified.

`cpu-freq` and `cpu-power` interact: both ultimately limit the same silicon, so
sweeping both often produces a flat region rather than a sharp optimum. Prefer
one unless you specifically want to study the interaction.

Let [geopm-probe-controls.sh](../scripts/geopm-probe-controls.sh) recommend a
starting set based on what the target actually supports.

## Validation happens before anything runs

Every specification is parsed and checked before the workload is launched, so a
malformed sweep costs no trials:

```console
$ geopmopt --sweep cpu-freq=3GHz:1GHz -- ./workload.sh
Error: min exceeds max in '3GHz:1GHz'
$ echo $?
1
```

Frequency sweeps (`cpu-freq`, `uncore-freq`, `gpu-freq`) are also checked
against the hardware range and step, so a range the hardware cannot apply
exactly fails the same way. The message lists every problem, the hardware
minimum, maximum, and step, and a `--sweep` that is valid and stays inside the
range you asked for. Use that sweep instead of guessing another step:

```console
$ geopmopt --sweep uncore-freq@board=800MHz:2.5GHz:850MHz -- ./workload.sh
Error: --sweep uncore-freq@board=800MHz:2.5GHz:850MHz cannot be applied exactly:
  step 850 MHz is not a multiple of the native step 100 MHz
  hardware: min 800 MHz (UNCORE::INITIAL_MIN_FREQ_KHZ), max 2.5 GHz (UNCORE::INITIAL_MAX_FREQ_KHZ), step 100 MHz (CPU_FREQUENCY_STEP)
  closest valid: --sweep uncore-freq@board=800MHz:2.4GHz:800MHz
```

If the only valid range inside the one you asked for is a single setting, the
`closest valid` line says so. `geopmopt` needs at least two settings in every
dimension and rejects one with `Only one setting available`, so widen the range
instead. `geopmgrid` accepts a single-point grid.

A hardware limit is read at the instances of its domain, such as packages or
GPUs, that belong to the swept domain: every instance for `@board`, and only its
own GPU for each dimension of `gpu-freq@gpu`. The sweep is checked against the
range they have in common: the highest minimum and the lowest maximum. An
instance whose limit cannot be read, or reads 0 or NaN, is left out with a
warning that names the signal, and the readable instances are still checked.

The `gpu-freq` step is only the average spacing of the driver's clock list, so
a GPU step or minimum off it produces a warning, not an error. A hardware limit
that cannot be read at any instance is skipped with a warning.

A default minimum, maximum, or step that `--sweep` does not give is read the
same way and has no fallback, see
[Where the bounds come from](#where-the-bounds-come-from). It must be a
positive number at every instance it is read at, except the step of a range of
one value, which needs none; otherwise the sweep is an error that names the
signal and the instance and shows how to give the value explicitly. A
`gpu-freq@gpu` sweep gives each GPU the defaults of its own range even if the
GPUs differ. At `@board` the range common to the GPUs is used, and the sweep is
an error if they have none, or if its span does not divide evenly by the step.

Note that `--list-metrics` returns before sweeps are parsed, and `geopmopt`
requires a launch command before it builds the sweep, so neither checks a sweep
on its own. `geopmgrid --sweep DIM@board` applies the same checks without a
workload and writes no control, unless `--write` is given, and
[geopm-probe-controls.sh](../scripts/geopm-probe-controls.sh) runs it for the
default sweep of each dimension.
