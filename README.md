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

The command panel runs, against a simulated root: a made-up tree of relays
and agents, commits arriving, jobs passing and failing. The daemon itself
isn't started. `docs/design.md` is the plan.

```
make            # build/panel on X11 (needs ../hxui), after its self-test
make test       # the self-test, offscreen
make win        # build/panel.exe (MinGW-w64)
```

## Parts (planned)

- `src/`: the `hxcc` daemon, C99 with a small Windows/POSIX layer. No UI.
  So far: `client.h`, what a client sees and sends, and `sim.c`, a
  simulated root behind it.
- `panel/`: the command panel, on
  [hxui](https://github.com/MicrogarbageLabs/hxui). Built.
- Clients still to come: a CLI, and the shame board (hxui, full screen).
- `docs/design.md`: how it will work, and what is still open.

## Licence

CC0 1.0: public domain where possible. See `LICENSE`.
