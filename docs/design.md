# hxcc: design

Status: draft, 2026-12-21. Built so far: the command panel (§13) against
a simulated root (2026-12-24); the daemon as one headless node, the first
part of milestone 1 (2026-12-25, §17). "hxcc" (hx
command center) is a working name.

hxcc is a CI server for the hx projects and anything else that tests with
[hxci](https://github.com/MicrogarbageLabs/hxci). hxci's own design leaves
"scheduling, commit batching, notifications, dashboards" to the CI server
that calls it; hxcc is that server. It watches repositories (git, svn,
mercurial, Perforce, fossil), builds and tests them on a tree of machines,
turns hxci's results into reports, tells whoever broke the build, and, if
an office wants it, puts their picture on a wall of shame.

Each decision below is marked **Decided** (agreed in discussion) or
**Proposed** (the current plan, still open to change).

---

## 1. Goals and non-goals

Goals:

- **Portable.** One executable and the files next to it. No installer, no
  system service required, no registry.
- **Headless first.** The daemon has no UI. The command panel, the CLI and
  the shame board are clients (§13).
- **A tree of machines.** A root controls relays and agents below it, to
  any depth, on separate machines or as several nodes on one machine.
  Rights only shrink going down the tree (§10).
- **hxci first.** hxci is a step type hxcc understands, not a shell command
  it runs blind (§6.4): it knows the statuses, the cache, `--affected`, and
  the run folders.
- **Any version control.** git, svn, hg, p4 and fossil through their own
  command-line tools (§7).
- **Blame that is right.** Nobody is emailed or shamed for a flaky test, a
  blocked test, a broken build machine, or someone else's commit (§11).
- **The family's habits.** C99, no downloads at build time, the hx config
  syntax, Windows and POSIX through a small platform layer, CC0.

Non-goals:

- Being a general-purpose CI for every language. Steps run any command,
  but only hxci gets first-class handling.
- A web UI. The clients are hxui programs and a CLI.
- Hosting repositories, code review, or pull requests.
- Self-updating agents (for now: §9.10).

---

## 2. Terms

| Term | Meaning |
|---|---|
| node | One running hxcc process, with its node file. |
| root | The node with no parent. Holds the people list, history and policy. |
| relay | A node with a parent and children. Schedules within its subtree. |
| agent | A node with a parent and no children. Runs jobs. |
| client | A command panel, CLI or shame board connected to a node. Runs no jobs. |
| node file | A node's configuration: `hxcc.node` beside the executable (shared by every node there), and `nodes/<name>/hxcc.node` (its own). |
| machine | The computer; one hxcc folder, running one node or several. |
| project | A repository (plus sibling checkouts) that hxcc builds and tests. |
| pipeline | A project's stages, from its `.hxcc` file. |
| stage | Steps that run together on one agent. |
| job | One run of one stage, with a lease (§9.6). |
| culprit | The commit (and person) a failure is blamed on. |

---

## 3. Architecture

**Decided.** One executable, `hxcc`. Its role comes from its node file:
with no parent it is the root; with a parent and children it is a relay;
with a parent only it is an agent.

```
                 [root]  ◀── command panel, CLI, shame boards
                /   |   \
   [relay: winfarm] [mac01]  [relay: device lab]
      /       \                  /          \
  [win01]  [win02-a] [win02-b]  [pi-kms]   [devkit]
                 (two nodes, one machine)
```

- Children dial their parent. Only the root and relays listen, so agents
  need no open ports and work behind NAT and firewalls.
- The daemon never links hxui. Clients connect over the same protocol as
  agents (§9.9).
- Several nodes on one machine talk over loopback, through the same
  protocol, with no special local path.

Source layout (proposed), following hxci: `plat.h` (threads, processes,
files, time, sockets) implemented by `plat_win32.c` and `plat_posix.c`;
everything else plain C99. hxci's `plat_*`, `json.c`, `sha256.c` and
`glob.c` are the starting point; hxplay's `net.c` and MicrogarbageOS's
`host_tcp.c` have socket code to borrow.

---

## 4. Files and nodes

**Decided:** configuration lives next to the executable. **Proposed:** each
node has its own folder.

```
hxcc/
  hxcc[.exe]
  hxcc.node             shared defaults for every node here
  people                VCS identities → people (root only, §5.4)
  photos/               shame board photos (root only)
  nodes/
    win02-a/
      hxcc.node         this node: name, parent, labels, slots
      secrets           mail password, tokens (owner-only permissions)
      keys/             this node's keypair, the parent's pinned key
      outbox/           unsent results (§9.6)
      work/<project>/   checkouts, and hxci's --temp
      artifacts/        content-addressed store (§9.7)
      state.db          hxql: history (root and relays)
      log/
    win02-b/ ...
```

`hxcc --node win02-a` picks the folder; with one node, the name can
be left out. If the executable's folder is not writable (installed under
Program Files or `/usr/bin`), hxcc uses the user's data folder instead and
says so at startup.

---

## 5. Configuration

### 5.1 Syntax

**Decided:** hxide's `.hxproj` syntax, for every hxcc file, so the family
has one format for hand-written project files. (hxci.toml stays TOML.)

- `key = value`; everything after `=` is the value, as typed.
- Keys may repeat; order is kept (steps are repeated `run =` lines).
- Sections are named: `[stage linux]`, `[person dana]`, `[project hxui]`.
- `#` at the start of a line or after whitespace begins a comment.
- `;` never starts a comment, so a shell command's `make clean ; make test`
  stays whole. **Decided:** hxide made the same change (commit `4dfbedd`),
  so the family keeps one rule.

`src/conf.c` reads it, and edits it in place the way hxide's
`proj_text_set` does: one key or one section changed, the file's spacing
and comments kept (`conf_text_set`, `conf_text_rename`, `conf_text_drop`).
That is how the command panel edits a node file without losing its
comments.

### 5.2 Who owns what

| File | Where | Owner | Holds |
|---|---|---|---|
| `.hxcc` | each repo | the project | stages, steps, artifacts, triggers |
| `hxcc.node` | next to the executable / node | whoever runs the node | parent, listen address, labels, projects watched, mail, policy |
| `people` | root | whoever runs the root | identities, emails, photos, shame opt-in |
| `secrets` | node | whoever runs the node | passwords and tokens; never sent anywhere but where a job needs them |

A pipeline changes with its code, so it lives in the repo. Passwords and
photos never do. For a repo hxcc cannot commit to, the node file can define
the pipeline inline.

**Policy only tightens.** A repo's `.hxcc` can ask for less than its
node file allows (`shame = no`), never more: the same rule as the tree.

### 5.3 Node files

```ini
# hxcc.node (root)
[node]
name   = root
listen = 0.0.0.0:7420

[project microgarbage]
repo     = git https://github.com/MicrogarbageLabs/MicrogarbageOS.git
pipeline = .hxcc                     # in the repo, or inline sections here
notify   = blame                     # blame | owners | list:<address> | none
shame    = yes

[project hxci]
repo = git https://github.com/MicrogarbageLabs/hxci.git

[mail]
url     = smtps://smtp.example.com:465
from    = ci@example.com
command = curl                       # or "msmtp -t", "sendmail -t"
```

```ini
# nodes/win02-a/hxcc.node (agent)
[node]
name   = win02-a
parent = hxcc://winfarm.example.com:7420
labels = windows x86_64 msys2 msvc
slots  = 4
shell  = sh                          # MSYS2; or cmd
```

### 5.4 People

```ini
[person dana]
email = dana@example.com
vcs   = git:dana@example.com git:dana@users.noreply.github.com svn:dana p4:dmorgan
photo = photos/dana.png
shame = yes                          # opt-in; default no
```

svn, p4 and some hg setups record user names, not emails, so this table
is how a commit becomes a person. An unmapped identity is reported to the
admins and never shamed.

---

## 6. Pipelines

Example: Microgarbage OS, which today does this by hand in GitHub
Actions (build on Linux, cross-build for Windows, run the Windows test
programs on a Windows machine).

```ini
# .hxcc
name  = microgarbage
with  = hxci                         # sibling checkout: ../hxci

[trigger]
commit   = main feature/*
quiet    = 3m                        # batch commits arriving within 3 minutes
upstream = hxci                      # a new hxci commit reruns this project
nightly  = 02:00                     # --no-cache --strict

[stage linux]
on    = linux x86_64 mingw lld asan
run   = ci/build.sh guests
run   = for t in linux linux-presched linux-audio-small; do ci/build.sh $t san; done
run   = for t in windows windows-presched windows-audio-small; do ci/build.sh $t; done
hxci  = run
keep  = build/windows*/**/run_tests_*.exe build/guests/**

[stage windows]
after = linux
on    = windows
take  = linux
hxci  = run --config hxci-windows.toml
```

### 6.1 `with`: sibling checkouts

Every hx project expects its dependencies beside it (`../hxci`,
`../hxmix`). `with =` makes that a feature: hxcc checks them out side by
side and records the revision of each in the run.

### 6.2 Triggers

| Key | Meaning |
|---|---|
| `commit` | Branches (globs) to watch. |
| `quiet` | Wait this long after a commit for more; test the tip of the batch. |
| `upstream` | Other projects whose commits rerun this one (e.g. every hx project on `hxci`). |
| `nightly` / `at` | Times of day (`at` takes cron syntax). Nightly runs are full: `--no-cache --strict`. |
| `after` | Run when another project's pipeline passes. |

A newer batch replaces a queued one that has not started.

### 6.3 Stages and steps

- `on =` lists the labels an agent must have.
- `after =` orders stages; stages without it run in parallel.
- `run =` lines run in order through the agent's shell, from the project
  folder. A step that fails stops the stage. **Proposed:** `sh` everywhere
  (MSYS2 on Windows, as every hx project already builds there); an agent
  can say `shell = cmd`.
- `env = NAME=value`, and `secret = NAME` to receive a secret by name (only
  if the agent is allowed it, §10).
- `timeout =` for the whole stage (default 60m).
- Machine setup (such as the `vm.mmap_rnd_bits=28` that ASan needs on new
  kernels) is the agent's business, not the pipeline's: it is how an agent
  earns the `asan` label.

### 6.4 The hxci step

`hxci = <args>` runs hxci with arguments hxcc adds:

- `--temp <node>/work/<project>`, so nodes never share run folders,
  caches or `durations.json`.
- `--junit` and `--json`, so hxcc gets the results without the pipeline
  asking.
- On commit runs: `--affected --since <last green revision on this agent>`
  with git, or `--changed <file>` with the file list hxcc computed itself
  for other version control. The first run on an agent runs everything.
- On nightly runs: `--no-cache --strict`.

hxci is built from the `with` checkout (`cc -std=c99 -O2 -o hxci src/*.c`
without the other platform's file, as the projects' workflows do) and the
result is cached per hxci revision on each agent. Each project is tested
against the hxci it was triggered with.

### 6.5 Artifacts

`keep =` (globs) stores files at the end of a stage; `take = <stage>`
unpacks them before a stage starts, at the same paths, so a later stage's
globs (`hxci-windows.toml`'s) match unchanged. Stored by content (§9.7).

Matrices: not yet. A loop in a `run` line covers what the projects need;
`[stage x for a b c]` can come when a second project needs it.

---

## 7. Version control

Each system is an adapter that runs its own command-line tool, as hxci
runs git:

| Operation | Meaning |
|---|---|
| `head(branch)` | Current revision. |
| `checkout(rev, dir)` | Clean or incremental. |
| `changes(from, to)` | Commits: revision, author identity, time, message, files. |
| `changed_files(from, to)` | Paths, relative to the repo root; fed to `hxci --changed`. |

Adapters: git and svn first, then hg, p4 and fossil.

Changes are found by polling (default every 60 s, per project). A webhook
receiver is optional and only on the root or a relay. Polling works with
no open ports, so it is always there underneath.

---

## 8. Scheduling

- Only the root and relays schedule; agents only run what they are given.
- A job needs an agent whose labels include the stage's `on`, with free
  slots.
- **Affinity:** a project goes back to the agent that ran it last when it
  can. hxci's result cache and `durations.json` are per machine, so this is
  where `--affected` and the critical-path order pay off.
- **Delegation:** the root sends a job to the relay above the agents that
  match; the relay picks the agent and holds the lease.
- Priorities: manual > commit > upstream > nightly. Within one class,
  oldest first.
- Schedules (`nightly`, `at`) are evaluated by the root in its own clock.
  Agents never schedule.

---

## 9. Agent protocol

### 9.1 Connection

- The child dials the parent (TCP). Reconnects back off exponentially with
  jitter, up to about 60 s.
- Heartbeats both ways every 15 s; three missed and the peer is offline.

### 9.2 Handshake

**Proposed:** Noise `IK_25519_ChaChaPoly_BLAKE2b` on
[Monocypher](https://monocypher.org) (one C file, CC0 / BSD-2, audited).
No TLS and no certificates between nodes: keys are pinned, as with SSH
and WireGuard.

```
prologue: "hxcc/1"
child  → parent:  e, es, s, ss  + {hello}
parent → child:   e, ee, se     + {welcome}
```

The child knows the parent's key from enrollment, so IK takes one round
trip. The parent then:

- **Known child key:** session.
- **Unknown key, valid one-time token in `hello`:** enroll. The key is
  stored with the capabilities and labels the token granted; the token is
  spent.
- **Otherwise:** drop the connection, and rate-limit unknown keys per
  address.

Enrollment: on the parent, `hxcc enroll --caps run --labels windows`
prints `hxcc://host:port#<parent key>/<token>`; on the child, `hxcc join
<that string>`.

The implementation is checked against the published Noise test vectors,
as hxci's `sha256.c` is against FIPS's.

### 9.3 Frames

Noise messages are at most 65535 bytes:

```
u16 length | encrypted( u8 type | u32 channel | payload )
```

Channel 0 is control. Each job's logs and each artifact transfer get their
own channel. Control frames go first; other channels take turns, so a big
upload never holds up a heartbeat or a cancel. Rekey every 2^20 frames or
hour.

### 9.4 Encoding

Control messages are JSON (hxci's `json.c`): small, and `hxcc --trace`
prints a node's conversation as text. Log and artifact chunks are raw
bytes.

### 9.5 Messages

| Message | Direction | Purpose |
|---|---|---|
| `hello` | child → parent | protocol versions, name, OS and architecture, labels, free slots and disk, hxci revisions built, jobs running or with unsent results |
| `welcome` | parent → child | capabilities, assigned labels, config hash, parent's clock |
| `ready` | child → parent | free slots (jobs are pulled, never pushed) |
| `assign` | parent → child | job id and epoch, revisions, stages, artifacts to fetch, that job's secrets |
| `accept` / `decline` | child → parent | decline with a reason (missing toolchain) and the job goes elsewhere |
| `progress` | child → parent | steps started and finished, exit codes, hxci test events (§16) |
| `log` | child → parent | output, only while a client is watching; otherwise kept on the agent and sent with the result |
| `have` / `want` / `put` | both | artifacts by hash (§9.7) |
| `result` | child → parent | job id, epoch, `summary.json`, JUnit, artifact hashes |
| `cancel` / `drain` | parent → child | stop a job; finish current work and take no more |
| `subscribe` | client → node | event streams a client wants (§9.9) |

### 9.6 Leases and the outbox

- Every assignment is a lease `(job id, epoch)`. A child that stays offline
  past the lease timeout (default 10 minutes, per project) loses it: the
  job is queued again with epoch + 1.
- Only the current epoch's result is accepted. A late result from a lost
  lease is logged and dropped, so a job never has two results and an old
  failure never blames anyone after a newer run passed.
- Agents keep job state and unsent results in `outbox/` (written to a
  temporary file and renamed, as hxci writes `durations.json`). After a
  crash or reboot, `hello` lists them and the parent answers, per job,
  send or drop.
- Jobs keep running while the connection is down.

### 9.7 Artifacts

An artifact is a list of (path, SHA-256, size). The receiver says which
hashes it has; only the rest cross the network. Artifacts stay on the
lowest node that has them and go up only when asked: summaries always go
to the root (reports and blame need them), a large log bundle stays on its
relay until someone opens it. Each store is trimmed as hxci trims its
cache: by age, then least recently used down to a size limit.

### 9.8 Relays and addresses

Nodes are named by path: `root/winfarm/win02-a`. A relay forwards what is
for its subtree and handles the rest. Going up, it sums its subtree's
state (agents, busy, labels) instead of forwarding every heartbeat; detail
goes up only to a client that asks.

### 9.9 Clients

The command panel, CLI and shame board enroll like children, with the
`client` role: no `ready`, no `assign`. What they receive is what their
capabilities allow:

| Client | Capabilities | Gets |
|---|---|---|
| command panel | `view`, `admin` | everything; edits node files, cancels, drains |
| CLI | `view`, `run` | status, logs, manual runs |
| shame board | `view.shame` | shame and redemption events and photos only |

### 9.10 Versions and upgrades

`hello` gives the protocol versions a node speaks; the parent picks the
highest both share or refuses with a message that says which node needs
what. Mixed versions are normal while upgrading: root first, one version
of compatibility kept. Pushing new hxcc binaries to agents needs signed
releases and waits until later.

---

## 10. Security

- **Capabilities only shrink down the tree.** A node grants its children
  at most what it holds: `run`, `run:<project>`, `secret:<name>`,
  `schedule`, `view`, `view.shame`, `admin`. They are checked on every
  request, so revoking takes effect at once.
- **Revoking** a node deletes its key on its parent; everything below it
  is cut off with it.
- **Secrets** go only to a node allowed them, only inside the `assign` of a
  job that names them, and are not written to the agent's disk.
- **Limit of trust:** a relay is trusted with its subtree. A compromised
  relay can damage what is below it and nothing above it.
- Steps run arbitrary commands from the repo. An agent runs only projects
  its capabilities name, and should run as a user with no more rights than
  its builds need.

---

## 11. Results, blame and reports

### 11.1 What hxci's statuses mean to hxcc

| hxci | hxcc |
|---|---|
| `PASS`, `CACHED` | pass |
| `FAIL`, `CRASH`, `TIMEOUT` | failure; blame (§11.2) |
| `BLOCKED` | never blamed; the root failure is |
| `FLAKY` | passes; reported to the test's owner, never shamed |
| `SKIP` | not a failure; a test skipped on every agent is reported (nothing runs it) |
| `ERROR`, exit code 2 | the build machine or config: admins, not the committer |
| a failing `run` step | build failure: blame (§11.2) |

### 11.2 Finding the culprit

1. The suspects are the commits between the last green run and the first
   red one, in this project and its `with` checkouts. An `upstream` commit
   (to hxci, say) is a suspect too.
2. For each suspect, `hxci affected --changed <that commit's files>`. A
   commit whose files cannot reach the failing test's binary is cleared.
   This uses the impact graph hxci already has, and needs no reruns.
3. One suspect left: that is the culprit. Several: all are named as
   suspects, with no shaming; optionally, idle agents bisect.
4. Before anyone is told, a failure must happen twice: the failing tests
   run again on the same agent. A pass the second time makes it flaky,
   not a culprit's.

### 11.3 Reports

- Each run: `summary.json` and JUnit from every agent, merged.
- Over time: pass rate, flaky tests, slowest tests and their trend (from
  hxci's durations), time broken per project.
- `hxci graph --dot`, colored by the last run, as the dependency picture.
- Written as HTML and JSON into the root's store, on a schedule or on
  demand.

### 11.4 Storage

**Decided** (2026-12-25): history goes in
[hxql](https://github.com/MicrogarbageLabs/hxql) on the root and relays,
once hxql reaches 1.0, so everything hxcc builds from stays CC0. SQLite
was the first plan: public domain, but with no fallback licence where a
dedication is not valid, as CC0 has. Until then, `history.jsonl`, read
and written only in `node.c`. Artifacts and reports are files.

---

## 12. Notifications

**Proposed:** hxcc writes the message (MIME, with the photo for a
nastygram) and hands it to the system `curl`: on Windows 10 and later,
macOS, and nearly every Linux, using the system's trusted certificates
(corporate CAs on Windows included). The same covers HTTPS webhooks
(Slack, Teams, Discord). `command =` swaps in `msmtp -t` or `sendmail -t`.
An internal relay can be plain `smtp://relay:25`.

The SMTP password is never on a command line (visible in `ps`): it goes to
`curl -K -` on standard input.

Escalation (per project, all optional):

| Broken for | Message |
|---|---|
| at once | polite: what broke, the suspect commit, the failure's first lines |
| 1 h | less polite |
| 1 day | the project's `escalate =` list is copied in |
| fixed | redemption: who fixed it, how long it was broken |

Templates are text files in the hxcc folder, so an office can write its
own tone.

Notifications go behind one interface (`notify_send`) and node links
behind another (`net_secure_*`), so a fully self-contained build (mbedTLS,
for an offline lab) could replace curl later without touching the rest.

---

## 13. Clients

- **Command panel** (hxui): the tree, queues, running jobs with live logs
  and hxci progress, history and reports; editing node files; cancel, drain,
  enroll.

  **Built, against a simulated root** (`panel/panel.c`, `src/sim.c`): the
  tree with each node's state and slots (approve an enrollment, drain,
  resume, remove); schedules (switch off, run now, add, delete); jobs
  (queued in run order, running with hxci's progress, finished with the
  suspect); the selected job's log. It talks to the root only through
  `src/client.h`: a view (the tree, schedules and jobs, as the root would
  send them) and commands. `hxcc_sim_open` fills the view in-process;
  the protocol of §9 will fill the same view, and the panel won't change.
  `make test` runs its self-test offscreen: a replayed script that
  clicks through every command and checks the result.

  **Built, the Nodes page** (`src/nfedit.c`): an hxcc folder on this
  machine (`--dir DIR`, else `HXCC_DIR`), its `hxcc.node` and each
  `nodes/<name>/hxcc.node` as tabs. A file's projects are listed
  with, for a node, the shared ones it gets as they are; a project's
  name, repository, branch and pipeline are edited in place (a rename
  renames its section), a project is added or removed, and a shared one
  is copied into a node to override it there. The row above the projects
  is the file's `[node]` settings (name, slots, labels, shell, poll, hxci,
  keep): an empty field shows what the node gets without it, the shared
  file's value or the default, and clearing one takes the key out. Each change is checked
  as hxcc reads the node files, the shared file under each node
  (`nodeconf_load_text`), and the panel shows why it wouldn't read. Save
  writes the changed files (a temporary file renamed over each), and
  refuses while the check fails or when a file changed on disk since it
  was read. The node reads its node files when it starts, so a change
  applies at its next start. Not yet: `people`,
  the node files of other nodes (through the root, once §9 is built),
  history beyond the jobs held, reports.
- **CLI** (`hxcc status`, `hxcc run <project>`, `hxcc log <job>`,
  `hxcc enroll`, `hxcc join`): the same over a terminal.
- **Shame board** (hxui, full screen): the current wall of shame with
  photos and a live "broken for 2h 14m" counter, the redemption of
  whoever fixed it, green streaks, and a leaderboard. hxui's KMS platform
  runs it on a Raspberry Pi with no desktop.

### 13.1 Shame rules

- Off unless the node file says `shame = yes`, and per person only with
  `shame = yes` in `people`.
- Only a culprit found by §11.2 (one suspect, failed twice). Never flaky,
  blocked, machine or config failures; never several suspects.
- Fixes are shown as prominently as breaks.

---

## 14. Dependencies

| What | Why | Licence |
|---|---|---|
| Monocypher (vendored) | node links | CC0 / BSD-2 |
| hxql (sibling checkout, from 1.0) | history | CC0 |
| hxui | clients only, not the daemon | the family's |
| curl, git, svn, hg, p4, fossil (run, not linked) | mail, webhooks, version control | their own |

Nothing is downloaded at build time.

---

## 15. Building

Like hxci: `build.sh` (POSIX) and `build.ps1` (Windows; MinGW gcc and
MSVC), C99, `-Wall -Wextra -Wpedantic -Werror` / `/W4 /WX`, building and
running the self-tests.

---

## 16. Changes wanted in hxci

- **`--events FILE`**: a JSON line as each test starts and ends, so the
  command panel shows progress while a run goes instead of after
  `summary.json`. **Built** (hxci `f225d40`); hxcc passes it on every
  hxci step.
- **`--run-name NAME`**: name the run folder after the hxcc job, to find a
  job's run on an agent.
- **Test owners** (optional): `.owner` in `HXTEST`, or a `CODEOWNERS`-like
  file, for when the person to tell is not the one who last changed it.

---

## 17. Milestones

1. **One node, headless.** Node file and `.hxcc` parsing, git and svn,
   triggers and the queue, the hxci step, history in hxql, email.
2. **The tree.** Protocol, Noise, enrollment, labels, relays, leases and
   the outbox, artifacts.
3. **Clients.** CLI, then the hxui command panel, then the shame board.
4. **Blame.** Culprit narrowing with `hxci affected`, reruns before
   blaming, escalation, redemption.
5. **More.** hg, p4 and fossil; bisection; webhooks; reports and trends.

**Milestone 1 so far** (2026-12-25): the node files (with several nodes) and
`.hxcc` parsing; git, through a mirror per project in `repos/` that polls
fetch into and checkouts clone from; commit triggers with `quiet`,
`upstream` and `nightly`, a newer batch replacing a queued one; the queue
by priority with one job per project at a time, `on =` labels checked
against the node's, `after =` ordering and skipping; jobs as a series of
`sh` actions driven from one thread (checkouts side by side, hxci built
once per revision from `with`, the steps, the hxci step with `--temp`,
`--junit`, `--events`, `--json` and `--affected --since` the last green
revision or `--no-cache --strict`); suspects named when a commit run fails
after a pass (the commits since, unnarrowed). History is `history.jsonl`
for now; each job keeps `jobs/<id>/` (its log, hxci's summary, JUnit and
events). Not yet: svn, hxql (waiting for its 1.0), email, `after` and
`at` triggers, `keep` and `take` between nodes, `shell = cmd`, the
manual trigger while serving (it waits for the CLI, §13).

---

## 18. Open questions

- The name.
- Whether hxui's own `tests/check.h` tests reach `summary.json`, or need
  moving onto hxtests before hxcc relies on hxci's results for hxui.
- Bisection: worth it once `hxci affected` narrows suspects, or not?
