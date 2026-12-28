# hxcc

A CI command center for projects tested with
[hxci](https://github.com/MicrogarbageLabs/hxci).

hxci runs tests; hxcc decides when and where. It watches repositories
(git, svn, mercurial, Perforce, fossil), builds and tests them on a tree of
machines, turns hxci's results into reports, and tells whoever broke the
build. One executable, configured by the files next to it: the same
program is the root, a relay that schedules a group of machines, or an
agent that runs jobs, and one machine can run several agents.

```ini
# .hxcc, in the repository
name = microgarbage
with = hxci                          # sibling checkout: ../hxci

[trigger]
commit  = main
nightly = 02:00

[stage linux]
on   = linux asan
run  = ci/build.sh linux san
hxci = run                           # hxcc adds --affected, --junit, --temp

[stage windows]
after = linux
on    = windows
take  = linux
hxci  = run --config hxci-windows.toml
```

Optional, and opt-in per person: a shame board that puts whoever broke the
build on the office wall, with their photo, until someone fixes it.

## Status

**The daemon** runs as one node (the start of milestone 1 in
`docs/design.md`): it watches git repositories, turns commits, upstream
commits, nightly times and `hxcc run` into runs, and runs each stage on its
own slots. The steps go through `sh`; the hxci step uses the hxci built from
the `with = hxci` checkout. Results go to `history.jsonl`, and each job's
log and hxci's summary go to `jobs/<id>/`. Not yet: svn, history in hxql
(at its 1.0), email, the tree of nodes, and the protocol the command
panel will use.

```ini
# hxcc.node, next to the hxcc executable
[node]
name   = desk
slots  = 2
labels = linux x86_64

[project hxuml]
repo = git https://github.com/MicrogarbageLabs/hxuml.git
[project hxui]                       # siblings are projects too
repo = git https://github.com/MicrogarbageLabs/hxui.git
[project hxci]
repo = git https://github.com/MicrogarbageLabs/hxci.git
```

```
./build.sh                 # build/posix/hxcc and its self-tests (needs ../hxci)
hxcc check                 # read the node files and each project's pipeline
hxcc run hxuml             # run a pipeline now: exit 0 passed, 1 failed, 2 error
hxcc                       # serve: poll, queue and run until Ctrl+C
hxcc history               # the last jobs
```

**The command panel** has two pages. Root runs against a simulated root:
a made-up tree of relays and agents, commits arriving, jobs passing and
failing. Nodes edits the node files in an hxcc folder on this machine: the
settings (slots, labels and so on) and projects of `hxcc.node` and of
each node (add, rename, remove, a shared project overridden for one
node), keeping the files' comments,
checked as hxcc reads them before Save writes them.

```
make                         # build/panel on X11 (needs ../hxui), after its self-test
make test                    # the self-test, offscreen
make win                     # build/panel.exe (MinGW-w64)
build/panel --dir DIR        # the Nodes page edits DIR (else HXCC_DIR)
```

## Parts

- `src/`: the `hxcc` daemon, C99 with a small Windows/POSIX layer from
  hxci. No UI. `nodeconf.c` (hxcc.node and `.hxcc`), `vcs.c` (git
  mirrors), `node.c` (the queue and the jobs), `main.c`; `conf.c` reads
  the hx syntax and edits it in place, `nfedit.c` edits the node files
  for the panel. Also `client.h`,
  what a client sees and sends, and `sim.c`, a simulated root behind it.
- `panel/`: the command panel, on
  [hxui](https://github.com/MicrogarbageLabs/hxui).
- `tests/`: the daemon's self-tests, on hxci's harness.
- `.hxcc`: hxcc's own pipeline.
- Clients still to come: a CLI, and the shame board (hxui, full screen).
- `docs/design.md`: how it will work, and what is still open.

## Licence

CC0 1.0: public domain where possible. See `LICENSE`.
