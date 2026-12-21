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

Design only; nothing is built yet. `docs/design.md` is the plan.

## Parts (planned)

- `src/`: the `hxcc` daemon, C99 with a small Windows/POSIX layer. No UI.
- Clients: a CLI, and the command panel and shame board on
  [hxui](https://github.com/MicrogarbageLabs/hxui).
- `docs/design.md`: how it will work, and what is still open.

## Licence

CC0 1.0: public domain where possible. See `LICENSE`.
