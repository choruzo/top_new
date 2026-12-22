# mtop

Español: [README.es.md](README.es.md) · Manual: `man mtop`

**mtop** is a process monitor for Linux in the spirit of `top` and htop,
built to be friendly and easy to customise: split the screen into the panels
you want, pick the columns, colours and theme, and save it all from inside
the program. It is one small static binary (about 370 KB, no ncurses, no
shared libraries) that reads `/proc` and `/sys` directly, so it runs on
anything from a Raspberry Pi to a server. Modern terminals get true colour
and mouse support; the Linux console gets an ASCII, 16-colour fallback. It
also has a **rule guard** that can notify, stop or kill processes that cross
a limit, meant for bounded tests ("if my test uses more than 2 GB for 5 s,
terminate it").

![mtop demo: tree, filter, detail, setup, server layout and a guard rule stopping a test](docs/demo.gif)

| | |
|---|---|
| ![Tree view following a process](docs/screenshots/tree-follow.png) | ![Process detail](docs/screenshots/detail.png) |
| Tree view (`t`) following a process (`f`) | Process detail (`Enter`) |
| ![Guard after firing](docs/screenshots/guard-fired.png) | ![Server layout](docs/screenshots/layout-server.png) |
| A test launched with a rule; the guard terminated it | `--layout server`: CPU graph, network and disks |
| ![Setup screen](docs/screenshots/setup.png) | ![Linux console](docs/screenshots/v1-linux-console-ascii.png) |
| Setup screen (`S`): layout, columns, colours, options | Linux console without UTF-8 (`TERM=linux LANG=C`) |
| ![GPU panel](docs/screenshots/v1.1-gpu-panel.png) | ![Profiles tab](docs/screenshots/v1.1-profiles.png) |
| `gpu` panel and `graph:gpu` with a VA-API encode running | Setup screen, Profiles tab: switch, save, delete |

More screenshots (light theme, threads, cgroup filter, 60×20) are in
[docs/screenshots](docs/screenshots).

## Install

The installer downloads the static binary of the latest release for your
architecture (x86_64, aarch64 or ARMv7), checks it against the release's
`SHA256SUMS` and installs it with its man page in `~/.local` (or in
`/usr/local` when run as root):

```sh
curl -fsSL https://raw.githubusercontent.com/choruzo/top_new/main/install.sh | sh
# or, without curl:
wget -qO- https://raw.githubusercontent.com/choruzo/top_new/main/install.sh | sh
```

It reads three environment variables:

| Variable | Effect |
|---|---|
| `PREFIX=/opt/mtop` | install into `$PREFIX/bin` and `$PREFIX/share/man/man1` |
| `MTOP_VERSION=v1.0` | install that release instead of the latest one |
| `UNINSTALL=1` | remove the binary and the man page |

For example `curl -fsSL …/install.sh | PREFIX=/opt/mtop sh`. To read the
script first: `curl -fsSLO …/install.sh && sh install.sh`. Add `~/.local/bin`
to your `PATH` if your distribution does not.

**Manual download.** The [releases](https://github.com/choruzo/top_new/releases)
have `mtop-linux-x86_64`, `mtop-linux-aarch64` and `mtop-linux-armv7`
(static, musl) plus `SHA256SUMS`:

```sh
sha256sum --ignore-missing -c SHA256SUMS
chmod +x mtop-linux-x86_64 && ./mtop-linux-x86_64
```

**Packages.** Releases also carry `.deb` files (`sudo dpkg -i
mtop_1.3_amd64.deb`, or `_arm64`) and `.rpm` files (`sudo dnf install
./mtop-1.3-1.x86_64.rpm`, or the `aarch64` one) from the
[release page](https://github.com/choruzo/top_new/releases). Recipes for Arch
Linux and Alpine are in [`packaging/arch/PKGBUILD`](packaging/arch/PKGBUILD)
and [`packaging/alpine/APKBUILD`](packaging/alpine/APKBUILD)
(`cd packaging/arch && makepkg -si`).

**From source.** Only a C11 compiler and `make` are needed:

```sh
make
make install PREFIX=~/.local    # ~/.local/bin/mtop and the man page
sudo make install               # PREFIX=/usr/local by default
make uninstall PREFIX=~/.local
```

`BINDIR`, `MANDIR` and `DESTDIR` are honoured for packaging.

## Quick start

```sh
mtop                          # interactive; press ? for help
mtop -d 1                     # refresh every second
mtop --layout server          # CPU graph, network and disks over the list
mtop --tree --hide-kthreads   # process tree without kernel threads
mtop -u root --sort=-mem      # one user's processes, biggest memory first
mtop -H -p 1234               # one row per thread, watch PID 1234
mtop --columns "pid user cpu res io_r io_w fds command"
mtop -b -n 3 -d 2             # three plain-text frames, 2 s apart
```

Batch mode (`-b`) is also chosen automatically when the output is not a
terminal. `mtop --help` lists every option; `man mtop` explains them.

Process columns (`--columns`, separated by spaces or commas): `pid`, `user`,
`pri`, `ni`, `virt`, `res`, `shr`, `state`, `cpu`, `mem`, `time`,
`threads`, `tgid`, `io_r`, `io_w`, `fds`, `pss`, `swap`, `gpu`,
`gpu_mem`, `cgroup`, `net_rx`, `net_tx`, `command`. The default is `pid user
pri ni virt res state cpu mem time command`; columns that need extra reads
(`shr`, `io_*`, `net_*`, `fds`, `pss`, `swap`, `gpu`, `gpu_mem`, `cgroup`)
cost nothing while hidden. `%CPU` 100 means one busy core.

`gpu` is the busiest DRM engine the process used since the previous sample
(amdgpu, i915, xe, nouveau and nvidia-open expose it in `fdinfo`), and
`gpu_mem` is its resident DRM memory. Both refresh every couple of seconds
because scanning every descriptor is not free.

`net_rx` and `net_tx` (`RX/s`, `TX/s`) are TCP bytes per second read and
acknowledged by the process's sockets since the previous frame. They need a
NETLINK_SOCK_DIAG dump and the socket inodes under `/proc/<pid>/fd`; that fd
walk runs at most every two seconds, so a socket opened just after a walk
shows up on the next one. Only TCP is counted (no UDP or QUIC), a socket
shared by several processes counts for the lowest PID, and other users'
processes need root: their fd links are unreadable and the value stays
unknown. A socket's first sample only sets the baseline, so a long-lived
connection does not appear as one huge spike.

## Time machine and recording

Press **F7** in the process list to inspect recent samples, including
processes that have since exited. Sampling starts when mtop opens.
Use `--history 15` to keep up to 15 minutes (default 5, maximum 60,
0 disables). The oldest samples expire first at 64 MiB.

Use Left/Right to step, Home/End to jump, Space to play or pause and
`[` / `]` to visit peaks. Each graph column represents one sample.
`^` marks the selection and `!` marks a crossing into 90% or higher CPU,
RAM, busiest GPU or busiest disk usage. Network totals exclude loopback.
Press `s` to cycle CPU, RSS, read and write sorting. Up/Down and PgUp/PgDn
scroll the process list. Esc returns to live mode or exits file replay.
History is read-only. Live sampling continues unless paused with `z`.
Live guard rules keep running. File replay never activates guard rules.

```sh
mtop --record session.mtop
mtop -b -d 2 -n 150 --record test.mtop >/dev/null
mtop --replay test.mtop
mtop -b --replay test.mtop  # one summary per sample
```

Recordings require a new private file (0600). Each sample includes all
collected tasks regardless of display filters, with PID, start time, short
name, CPU, RSS and I/O rates. Arguments and environment are omitted.
Tasks that exit between samples may be missed. Allow 96 bytes per sample
plus 80 bytes per task per sample and an 8-byte signature. Use `-n` to bound
disk use. Replay indexes the samples (up to 64 MiB of headers and metadata)
and loads the selected task list on demand.

From a built checkout, run `scripts/record-background.sh "$HOME/incident.mtop" 450`
to start a transient systemd user service with a two-second interval, independent
of your mtoprc rules. It stops after the requested sample count (default 450,
maximum 1800). Open the result with `./mtop --replay "$HOME/incident.mtop"`.

### Incident captures

You do not need to be recording when something happens: press `w` in F7 or F8
to save the history in memory, or let a guard rule do it.

```sh
mtop --rule 'system psi.mem > 20 for 10s -> snapshot'
mtop --guard --ttl 7200 --rule 'name:myserver rss > 2G -> snapshot'
```

The file has the history from before the trigger and the 30 seconds after it.
Another trigger in that time extends the same file, up to five minutes. Files
go to `$XDG_STATE_HOME/mtop/incidents` (usually
`~/.local/state/mtop/incidents`), private, and open with `--replay`. Automatic
ones are named `auto-DATE-TIME.mtop`; mtop keeps the 20 most recent within
256 MiB and deletes the oldest. Files saved with `w` (`snap-*`) are never
deleted. A guard without a UI (`--guard`, `D`) samples every process at the
`-d` interval while one of its rules uses `snapshot`. Captures need history,
so `--history 0` disables them.

## Comparing recordings

`mtop --compare baseline.mtop later.mtop` compares two recordings: A is
the baseline and B the later capture. It prints the mean, 95th percentile
and maximum of CPU, RAM, GPU, disk, network rates and PSI, then the ten
processes with the largest CPU mean change and the ten with the largest
resident-memory change. Processes are matched by name because PIDs change
between runs; those only in A are marked `gone` and those only in B `new`.
Unknown values stay unknown (`-`, or `null` in JSON). Add `--json` for one
JSON object on one line. The comparison runs before mtoprc is loaded and
cannot be combined with capture, replay, guard, CSV or benchmark options.

## Automatic diagnostics

Press **F8** in the process list to follow system health. A status indicator
such as `F8 !2` means two alerts are active. Left/Right inspect earlier
samples, F7 shows the processes at that instant and End resumes live tracking.
F8 also works from history and file replay. Graphs end at the selected sample.
Missing data appears as `?` or `-`.

- CPU, RAM, busiest GPU and busiest disk trigger at 90% or more for at least
  ten seconds across three or more consecutive samples. Pressure uses the
  same timing with PSI `some avg10` thresholds of 20% for CPU and 10% for
  memory and I/O. Top consumers are observations. Task I/O spans devices.
- RSS growth compares the same PID and start time at five checkpoints about
  ten seconds apart. Each increase must reach 1 MiB and the total must reach
  both 64 MiB and 25%. The largest qualifying increase is shown. Cache growth
  can look like a leak.
- A network surge requires two consecutive RX or TX rates at least four times
  the mean of four earlier checkpoints and at least 1 MiB/s above that mean.
  The two rates must be separate from the baseline. At ten-second intervals
  the baseline uses samples from 20, 30, 40 and 50 seconds ago.

Live diagnostics require history. Gaps over ten seconds reset evidence.
Use `./mtop --diagnose -d 2 -n 25` for one text report per sample, or
`./mtop --diagnose --replay session.mtop` for a recording. This batch mode
never activates guard rules. Interactive live rules continue while viewing F8.

**In F8**, Up/Down choose an alert. Enter opens the process behind it (or the
process list of that sample when it has exited) and `R` writes a guard rule for
it, ready to edit. `w`, in F7 or F8, saves the history to a file.

**For scripts**, `--diagnose --json` prints one object per sample and
`--exit-code` makes mtop finish with status 3 if anything was reported:

```sh
mtop --diagnose --json --exit-code -d 2 -n 25 > health.jsonl || echo "look at it"
jq -c 'select(.alerts != []) | {time, rules: [.alerts[].rule]}' health.jsonl
```

Each object has `time`, `tasks`, `metrics` (`cpu`, `ram`, `gpu`, `disk` and
`psi_*` in percent, `net_rx` and `net_tx` in bytes/s; unknown is `null`),
`status` (`collecting` until trends are available, `ok`, or `incomplete`),
`trend_seconds` and `alerts`. An alert has `rule` (`cpu`, `ram`, `gpu`, `disk`,
`psi_cpu`, `psi_mem`, `psi_io`, `net_rx`, `net_tx` or `rss_growth`), `value`,
`limit`, `unit`, `seconds`, `pid`, `comm` and `message`. In live mode there is
one line per refresh, so an alert that lasts is repeated.

**Limits** can be changed in `mtoprc` or in a profile. They are read at start.

```ini
alert.ram = 97%
alert.gpu = off
alert.net_rx = 20M
alert.rss_growth = 256M
alert.seconds = 30
```

`cpu`, `ram`, `gpu`, `disk` and `psi_*` take 1 to 100 percent. `net_rx` and
`net_tx` are the smallest increase per second, `rss_growth` the smallest total
increase. `alert.seconds` (5 to 60) is how long a load must last.
The `!` marks in F7 stay at 90%.

Version 1.3 reads 1.2 files without PSI. New recordings include PSI and need
a 1.3 or later reader.

## Keys

Press `?` (or `F1`) for the full list; the bottom bar shows the keys that
apply where you are.

| Keys | Action |
|---|---|
| `?` `F1` · `q` `F10` `Ctrl-C` | help · quit |
| `Tab` `Shift-Tab` · `Alt+arrows` | focus next/previous panel · resize the focused panel |
| `z` · `+` `-` · `Ctrl-L` | pause · refresh less/more often · repaint now |
| `S` `F2` · `W` | setup screen · save changed settings to `mtoprc` |
| `p` | switch profile (look only; guard rules never change) |
| `↑` `↓` `j` `k` `PgUp` `PgDn` `g` `G` | move the selection |
| `F6` · `<` `>` · `I` · `P` `M` `T` `N` | sort menu · previous/next column · invert · sort by CPU/memory/time/PID |
| `/` · `Esc` · `u` | filter by name · clear filter (text, cgroup, user) · pick a user |
| `c` · `K` · `H` · `t` | full command line · hide kernel threads · thread rows · tree view |
| `←` `→` · `*` | (tree) collapse/expand · expand all |
| `Space` · `U` | mark/unmark a process · clear marks |
| `x` · `F9` · `[` `]` | SIGTERM (asks first) · signal menu · nice −1/+1 |
| `f` · `w` · `Del` | follow the process · watch it (sparklines) · forget exited watches |
| `Enter` · `e` | process detail · show its environment |
| `R` · `a` · `d` · `D` | rule for this process · new rule · dry run on/off · leave rules running in the background |

With marked processes, `x`, `F9`, `[`, `]`, `w` and `R` act on all of them.
In the `graph` panel `[` `]` change the metric; `Enter` on a row of the
`cgroups` panel shows only that cgroup's processes; the `gpu` panel scrolls
its process list.

**Mouse** (when the terminal supports it): click to select or focus, double
click for the detail, wheel to scroll, click a column header to sort, drag
a panel border to resize. `Shift`+drag still selects text in most
terminals. `--no-mouse` or `mouse = off` disables it.

## Layouts and presets

The screen is a tree of splits. `vsplit` stacks two nodes, `hsplit` puts
them side by side; the size applies to the first one.

```
node  := split | panel
split := ("vsplit" | "hsplit") "(" size "," node "," node ")"
size  := N% | N | auto
panel := header | cpu | mem | topmem[:watch] | procs | watch
       | guard[:auto] | detail | disk | net | psi | temp | cgroups
       | graph[:metric] | gpu
```

Graph metrics: `cpu`, `mem`, `swap`, `load`, `net.rx`, `net.tx`, `disk.rd`,
`disk.wr`, `psi.cpu`, `psi.mem`, `psi.io`, `temp`, `gpu` (`graph:gpu`: the
busiest GPU that publishes a busy percentage). `topmem:watch` turns
into the watch panel while something is watched; `guard:auto` is a strip
that only appears while there are rules.

The `gpu` panel shows one block per card (from `/sys/class/drm`): name and
driver, a busy bar, VRAM used/total, current/maximum clock, and temperature
and power when the driver has them. A driver without a busy figure (i915,
xe, proprietary nvidia) says `busy n/a (i915 has no sysfs figure)` instead
of drawing an empty bar; with no card it says `no GPU found in
/sys/class/drm`. Under the cards, when there is room, it lists the
processes that use the GPU most (GPU% and VRAM from `fdinfo`; only your own
processes unless you are root). It only reads `fdinfo` while that list is
visible, and a short panel falls back to one line per card:

```sh
mtop --layout 'vsplit(auto, header, vsplit(50%, hsplit(55%, gpu, vsplit(50%, graph:gpu, mem)), procs))' \
     --columns 'pid user gpu gpu_mem cpu mem res command' --sort -gpu_mem
```

The `cgroups` panel shows one row per cgroup with summed process count, CPU
and RSS. Container cgroups show the container's name instead of its hash id
(`docker web-1`, `podman db`); Docker names need access to
`/var/run/docker.sock`, and Podman reads its `containers.json` files. With
`--proc-root` / `MTOP_PROC_ROOT` pointing at another root, no host container
source is read.

Three presets are built in: `default`, `server` and `laptop`
(`mtop --layout laptop`, or `layout = laptop` in `mtoprc`). Some examples:

```sh
# server preset: CPU and its history, network and disks above the list
mtop --layout 'vsplit(auto, header, vsplit(40%, hsplit(50%, vsplit(50%, cpu, graph:cpu), vsplit(50%, net, disk)), procs))'
# laptop preset: memory and CPU, temperatures and pressure
mtop --layout 'vsplit(auto, header, vsplit(40%, hsplit(50%, vsplit(auto, mem, cpu), vsplit(50%, temp, psi)), procs))'
# every system panel (best from 160×45)
mtop --layout 'vsplit(auto, header, vsplit(60%, hsplit(50%, vsplit(50%, graph:net.rx, vsplit(50%, psi, temp)), vsplit(50%, net, vsplit(50%, disk, cgroups))), procs))'
```

You do not have to write these by hand: the setup screen (`S` or `F2`)
splits, replaces, swaps and resizes panels on a live preview, and `W` saves
the result. A syntax error points at the column and exits with status 2:

```
$ mtop --layout 'vsplit(40% hsplit(50%, cpu, topmem), procs)'
mtop: layout: expected ',' at column 12
  vsplit(40% hsplit(50%, cpu, topmem), procs)
             ^
```

## Guard rules

A rule watches some processes (or the whole system) and acts when a
condition has held for a while:

```text
<selector> <metric> <op> <threshold> [for <duration>] -> <action>
```

| Part | Values |
|---|---|
| selector | `pid:N`, `name:STR` (case-insensitive substring of the name; `^` and `$` anchor it), `user:NAME` or `user:UID`, `children-of:N` (all current descendants), `cgroup:PATH` (every process in PATH or below it, like the cgroup filter), `system` |
| metric | per process: `cpu` (100% = one core), `rss`, `mem` (% of RAM), `threads`, `fds`, `io` (read + write bytes/s), `net` (TCP rx + tx bytes/s; unknown when it cannot be read); with `system`: `memavail`, `swap` (used), `psi` (memory *some* avg10), `psi.cpu`, `psi.mem` (alias of `psi`), `psi.io`, and the stall triggers below |
| op | `>` `<` `>=` `<=` |
| threshold | a number; `K` `M` `G` `T` are powers of 1024; `%` for `cpu`, `mem`, and for `rss`/`memavail`/`swap` as a share of RAM or swap; `io` and `net` accept `/s` |
| duration | `500ms`, `5s`, `1m`; without `for` it fires on the first sample |
| action | `notify`, `stop`, `cont`, `term`, `kill`, `term, kill after 3s`, `exec "command"`, `snapshot` (see [Incident captures](#incident-captures)) |

Stall triggers are `system` rules with a different tail:

```text
system stall.mem > 150ms [in 1s] -> kill largest rss
```

`stall.cpu`, `stall.mem`, `stall.io` and the `.full` variants
(`stall.mem.full`, `stall.io.full`) use stall time in `ms` or `us`; the
window after `in` is 500ms to 10s (1s by default), only `>` is accepted and
`for` is not used. mtop registers a kernel PSI trigger so it reacts within
the window; if the kernel refuses it (no PSI, no unprivileged triggers, a
window that is not a multiple of 2s, or a non-procfs `--proc-root`) it
samples the `total=` counter every tick with the same threshold and window
and logs one info line.

With `system`, a signal action needs a target: `term largest rss`,
`kill largest cpu of user:1000`, `stop largest cpu`. A process `net` value
that cannot be read (another user's sockets, no netlink, a fixture root) is
`-1` and never satisfies a condition.

Rules come from `--rule` (repeatable), `rule = ...` lines in `mtoprc`, or
the UI (`R` on a process, `a` for a blank rule with templates on `Tab`).

```sh
# try a rule first: log what would happen, act on nothing
mtop --guard --dry-run --ttl 30 --rule 'name:stress rss > 2G for 5s -> term, kill after 3s'

# launch a test and stop it if it burns more than two cores for 5 s
mtop --rule 'name:^mytest$ cpu > 200% for 5s -> stop' -- ./mytest

# headless: when available memory drops below 5%, terminate the biggest process of uid 1000
mtop --guard --ttl 600 --rule 'system memavail < 5% for 2s -> term largest rss of user:1000'

# run a command instead of sending a signal
mtop --rule 'pid:4321 fds >= 900 -> exec "logger mtop: $MTOP_PID has $MTOP_VALUE fds"'
```

How it behaves:

- The condition must hold on **every** sample for the whole duration; one
  sample under the limit resets it. Samples are taken every 0.25 s
  (`--guard-interval`, 0.05 to 60).
- A process rule fires once per process (PID + start time); a `system` rule
  re-arms after a full duration back under the limit.
- **Safeguards that cannot be turned off:** PID 1, mtop itself and its
  ancestors, and kernel threads are never signalled; the process start time
  is checked again right before every signal, so a reused PID is never hit.
  Normal permissions apply.
- **Dry run** (`--dry-run`, `d` in the UI, `dry_run = on`) evaluates and
  logs (`would term …`) but sends no signal and runs no command.
- `mtop … -- CMD ARGS` launches CMD in its own process group with its output
  in `$XDG_RUNTIME_DIR/mtop/PID.log` and reports its exit status and peaks.
  With `--guard` there is no UI: the log goes to stderr and mtop returns the
  command's status.
- Headless and background guards are bounded: they stop when every process
  they matched is gone or when `--ttl` expires (3600 s by default).
  `D` leaves the rules running after you quit; `mtop --guard-list` and
  `mtop --guard-stop PID` manage them.

The guard is for tests, not a hard limit. For that, use the kernel's
cgroups, e.g. `systemd-run --scope -p MemoryMax=2G ./mytest`.

## Configuration

Settings live in `$XDG_CONFIG_HOME/mtop/mtoprc` (usually
`~/.config/mtop/mtoprc`); `--config FILE` uses another file. One
`key = value` per line, `#` starts a comment, values may be quoted. Command
line options win over the file. The easiest way to write it is to change
things in the UI and press `W`: only the settings you changed are saved,
and comments, rules and other lines are kept as they were.

```ini
layout = server
columns = pid user cpu mem res state time command
sort = -cpu
delay = 1.0
theme = light
color.cpu_high = #e05555 bold
color.selection = #000000 on #ffd75f
hide_kthreads = on
rule = name:stress rss > 2G for 5s -> term, kill after 3s
dry_run = on
```

| Key | Value (default) |
|---|---|
| `layout`, `columns`, `sort` | as `--layout`, `--columns`, `--sort` (`-col` descending, `+col` ascending) |
| `delay` | seconds between refreshes, 0.1 to 3600 (`2.0`) |
| `colors` | `auto`, `none`, `8`, `16`, `256`, `true` (`auto`) |
| `ascii`, `mouse` | `auto`, `on`, `off` (`auto`) |
| `theme` | `dark`, `light`, `high-contrast` (`dark`) |
| `color.<role>` | `FG [on BG] [bold] [dim] [reverse]`, colours as `#rrggbb` or `default` |
| `cmdline`, `hide_kthreads`, `tree`, `threads`, `dry_run` | `on` / `off` (`off`) |
| `user` | only this user's processes (empty: all) |
| `watch_pids`, `watch_name` | PIDs (comma separated) or a name substring to watch |
| `rule` | a guard rule; repeat the key for more |
| `guard_interval`, `guard_ttl` | guard sampling seconds (`0.25`); headless/background lifetime in seconds (`3600`) |
| `alert.<name>` | diagnosis limits, see [Automatic diagnostics](#automatic-diagnostics) |
| `profile` | profile to apply after this file (empty: none) |

### Profiles

A profile is a named overlay in `$XDG_CONFIG_HOME/mtop/profiles/NAME.rc`
(usually `~/.config/mtop/profiles/NAME.rc`), with the same keys as
`mtoprc`. The effective configuration is built-in defaults, then `mtoprc`,
then the profile, then command-line options; a profile only needs the keys
it changes. Select one with `--profile NAME` or `profile = NAME` in
`mtoprc`; `--profile ""` disables the profile selected by `mtoprc`.

```sh
mtop --profile server
mtop --list-profiles
```

Names use letters, digits, `.`, `_` and `-`, do not start with a dot and
are at most 32 bytes. A profile file cannot select another profile (no
chains). Profiles are plain files: edit them directly, or copy the keys
you want to differ from `mtoprc`.

**Switching at run time.** `p` opens a menu with the saved profiles (the
active one checked) and `(none)` for `mtoprc` alone; the choice applies at
once. The setup screen has a **Profiles** tab too (`S`, then `5`): `Enter`
switches, `n` saves the current settings as a new profile, `o` overwrites
the selected one and `Del` deletes it (both ask `y/N`; deleting the
profile that `mtoprc` selects also removes its `profile =` line). A saved
profile holds the same keys `W` writes to `mtoprc` (layout, columns, sort,
theme, delay, tree, cmdline, hide_kthreads, threads, mouse, ascii) with
their current values, plus the custom colours; other lines of an existing
file are kept. The active profile is shown on the status line, next to the
delay, and `W` also stores the choice as `profile =` in `mtoprc`.

A switch changes the look only: layout, columns, sort, theme and colours,
delay, tree and thread view, and the user, command-line and kernel-thread
filters. **It never adds or removes guard rules**: `rule` lines in a
profile only apply at startup. `--colors`, `--ascii` and `--no-mouse`
describe the terminal and stay in force across a switch; the other
command-line settings give way to the profile you pick.

**Themes and colours.** Themes are defined in 24-bit colour and quantised
to whatever the terminal offers (256, 16, 8 or none). Any role can be
overridden with `color.<role>`. Roles: `default`, `dim`, `label`, `value`,
`border`, `border_focus`, `title`, `title_focus`, `col_header`,
`col_sorted`, `selection`, `selection_dim`, `status`, `status_key`,
`alert`, `cpu_low`, `cpu_mid`, `cpu_high`, `mem_used`, `mem_cache`, `swap`,
`bar_track`, `state_run`, `state_bad`, `state_stop`, `mark`, `watched`,
`tree`, `guard_armed`, `guard_pending`, `guard_fired`, `rx`, `tx`, `graph`,
`link_up`, `link_down`. An unknown key, role or value is reported as
`file:line: message`.

You can also edit them in the **Colors** tab of the setup screen (`S`):
the list shows the themes and then every role with a sample (`*` marks the
customised ones). `Enter` on a theme uses it; on a role it opens the colour
editor:

![Colour editor](docs/screenshots/v1.1-color-editor.png)

- foreground and background, each `default` or RGB with R, G and B rows:
  `←`/`→` change a channel by 1, `[`/`]` (or `-`/`+`, `PgDn`/`PgUp`) by 16,
  `#` types `#rrggbb` or `#rgb`, `Space` switches between default and RGB;
- `bold`, `dim` and `reverse` (`b`, `d`, `r`, or `Space` on the row);
- a short palette: `Space` (or a click) puts the colour into the
  foreground or the background, whichever you edited last;
- every change repaints the whole screen at once; `Enter` keeps it, `Esc`
  puts back what the role had (closing the setup screen with the editor
  open does the same), `x` (here or in the list) returns to the theme's
  colours;
- with 256, 16 or 8 colours a line tells what the colours become (the
  sample uses the same quantisation); without colours only the attributes
  show;
- with the mouse: click a bar to set the channel, an attribute to toggle
  it, a swatch to use it; the wheel moves a channel by 4.

`W` writes the changed roles as `color.<role>` lines (in place, or at the
end) and removes the lines of roles put back to the theme; the rest of
`mtoprc` is left as it was. A theme in the list is now applied with
`Enter`, not by moving over it.

## Scripting output

`--json` writes one JSON object per frame on one line (JSON Lines with
`-n N`): time, load, CPU, memory, tasks and one entry per process. Bytes are
integers, percentages have one decimal and unknown values are `null`.
Optional fields (`shr`, `io_r`, `io_w`, `net_rx`, `net_tx`, `fds`, `pss`,
`swap`, `gpu`, `gpu_mem`, `cgroup`) appear when the active columns ask for
them. `-u`, `-p`, `--hide-kthreads` and `--cmdline` apply as in batch mode.

```sh
mtop -n 1 --json | jq '[.procs[] | {pid, comm, res}] | sort_by(.res) | reverse | .[0:5]'
mtop -d 1 --json | jq -r '.procs[] | select(.cpu > 25) | "\(.pid) \(.cpu)% \(.comm)"'
mtop -n 1 --json --columns pid,user,cpu,res,shr,io_r,fds,command
```

`--csv` (implies `-b`) writes the active columns as RFC 4180 CSV: a header
of column IDs, raw values (bytes, one-decimal percentages, seconds), empty
fields for unknown values, CRLF line ends.

```sh
mtop -n 1 --csv --columns pid,user,cpu,command > procs.csv
```

`--guard-log FILE` (`-` for stdout) appends one JSON object per guard event,
flushed line by line, with `time`, `rule`, `event` (`pending`, `fired`,
`would_fire`, `rearmed`, `error`, `child_exit`, `info`), `action`, `pid`,
`comm`, `value`, `unit` and `message`.

`MTOP_FAKE_TIME` (seconds since the epoch) replaces the JSON `time` field;
the tests use it to get reproducible output.

## Terminal support

- **Colour** is detected: `COLORTERM=truecolor` gives 24-bit, `*-256color`
  gives 256, known terminals 16, others 8; `NO_COLOR` or `TERM=dumb` turn
  it off. `TERM=linux` always uses 16 colours, and GNU `screen` never gets
  24-bit. `--colors` forces a depth.
- **Glyphs** are UTF-8 (box lines, ⅛-step bars) when the locale is UTF-8,
  otherwise ASCII; `--ascii` forces ASCII.
- **Mouse** (SGR protocol) is enabled automatically on xterm-like
  terminals, tmux, screen, kitty, foot, alacritty, wezterm, konsole and
  others; not on the Linux console or unknown terminals, where everything
  works from the keyboard. On the console `Alt+←/→` switch virtual
  consoles; use `+`/`-` in the setup screen to resize instead.
- **Small and slow terminals:** columns hide by priority below 80 columns,
  panels fold to their title, and below 40×10 mtop shows `terminal too
  small`. After the first frame only changed cells are sent, so it is light
  over SSH.
- **Restricted `/proc`** (`hidepid`, containers without `/proc/stat`) is
  reported in the header, with a count of unreadable processes. `--proc-root` / `MTOP_PROC_ROOT` and
  `--sys-root` / `MTOP_SYS_ROOT` read from another directory.

## Limitations

- Linux only; prebuilt binaries for x86_64, aarch64 and ARMv7.
- The guard is meant for bounded tests and samples at intervals; it is not
  a resource limit (use cgroups for that). Rules on other users' processes
  need the usual permissions, and lowering nice (`[`) needs root.
- The text filter (`/`) is interactive only; batch, JSON and CSV filter by
  user, PID and kernel threads.
- Background guards cannot be detached while a command launched by mtop is
  still running.
- GPU data comes only from sysfs and `/proc/<pid>/fdinfo`, never a vendor
  library. The proprietary NVIDIA driver exposes almost nothing (name and
  driver only); the per-process `gpu`/`gpu_mem` columns work with amdgpu,
  i915, xe, nouveau and nvidia-open. i915 and xe do not publish a system-wide
  busy percentage, so the `gpu` graph is empty there even though the
  per-process columns work.

## Building and testing

```sh
make                           # ./mtop
make test                      # man page, batch output on fake /proc trees, guard and unit tests
make debug                     # ./mtop-debug with ASan and UBSan
make test BIN=./mtop-debug     # the same tests with the sanitizer build
make CFLAGS="-O2 -Wall -Wextra -Werror -std=c11" test   # what CI uses
make fuzz FUZZ_TIME=600        # libFuzzer (clang 18 in a container), 10 min per parser
tests/container/hidepid.sh     # a real /proc mounted with hidepid=2, in a container
```

The rule, layout, mtoprc and `/proc` line parsers have libFuzzer harnesses
in `tests/fuzz/`; `make test` replays their corpus and every past crash with
the normal compiler ([docs/fuzzing.md](docs/fuzzing.md)).

`make static ARCH=aarch64` (x86_64, aarch64, armv7), `make dist`,
`make deb` and `make rpm` build the release files (the static builds need
Docker). See
[docs/distribution.md](docs/distribution.md) (Spanish). Development notes,
the design and the history are in [README.es.md](README.es.md),
[ROADMAP.md](ROADMAP.md) and [CHANGELOG.md](CHANGELOG.md), in Spanish.
Issues and pull requests are welcome.

## License

Apache License 2.0; see [LICENSE](LICENSE).
