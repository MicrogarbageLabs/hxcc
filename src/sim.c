/* ============================================================
 *  sim.c -- a simulated hxcc root, for building clients before the
 *  daemon exists.
 *
 *  It keeps the view a real root would send: the tree of design §3
 *  (a relay for a Windows farm with two instances on one machine, a Mac,
 *  a device lab with an offline board, a Linux agent waiting to be
 *  enrolled), schedules from §6.2, and jobs scheduled as §8 says:
 *  labels, free slots, affinity, manual > commit > upstream > nightly.
 *  Commits arrive every few seconds; tests pass, fail and turn out flaky;
 *  a failure on a commit names its author as the suspect (§11.2's
 *  narrowing, without the rerun).
 *
 *  Everything is driven by poll's clock, so a seed and a clock give the
 *  same run every time.
 *
 *  C99. Public domain (CC0). No warranty.
 * ============================================================ */
#include "client.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LOG_LINES 48
#define STEP_MS   250
#define WARMUP_MS (5 * 60 * 1000)
#define DAY_MS    (24LL * 60 * 60 * 1000)

typedef struct {
    const char *name;
    const char *stage[3], *on[3];    /* a stage runs on agents with all of `on`'s labels */
    int tests;
    const char *suite[4];
} project;

static const project PROJECTS[] = {
    { "microgarbage", { "linux", "windows", NULL }, { "linux asan", "windows", NULL }, 420, { "kernel", "fs", "shell", "net" } },
    { "hxui",  { "linux", "windows", "kms" }, { "linux", "windows", "arm kms" }, 180, { "core", "text", "shapes", "gl" } },
    { "hxci",  { "linux", "macos", "windows" }, { "linux", "macos", "windows" }, 438, { "sched", "graph", "cache", "junit" } },
    { "hxide", { "linux", "windows", NULL }, { "linux", "windows", NULL }, 182, { "proj", "model", "build", "edit" } },
    { "hxql",  { "linux", NULL, NULL }, { "linux", NULL, NULL }, 260, { "parse", "plan", "exec", "index" } },
    { "hxmix", { "linux", "windows", NULL }, { "linux", "windows", NULL }, 120, { "mix", "wav", "ima", "reverb" } },
};
#define NPROJ ((int)(sizeof PROJECTS / sizeof PROJECTS[0]))

static const char *AUTHORS[] = { "alice", "bob", "carol", "dave", "erin", "frank" };

typedef struct { int n, head; char line[LOG_LINES][HXCC_LINE]; } joblog;

/* what the simulation knows about a job and the view doesn't show */
typedef struct {
    int64_t dur;                     /* how long it runs, ms */
    int fail_at[3], nfail, flaky_at;
    int logged;                      /* tests already written to the log */
    int64_t t_start;                 /* sim ms */
} jobplan;

typedef struct {
    hxcc_link base;
    uint32_t rng;
    int64_t t, wall0, mono0;         /* sim ms; wall ms at t = 0; poll's clock at the first poll */
    int started;
    int64_t next_commit;
    int next_job, next_sched, epoch;
    int affinity[NPROJ][3];          /* node that last ran each stage */
    joblog  logs[HXCC_MAX_JOBS];     /* parallel to view.jobs */
    jobplan plan[HXCC_MAX_JOBS];
} sim;

const char *hxcc_trigger_name(int t) {
    static const char *n[] = { "manual", "commit", "upstream", "nightly", "every" };
    return t >= 0 && t < 5 ? n[t] : "?";
}

const char *hxcc_job_state_name(int s) {
    static const char *n[] = { "queued", "running", "passed", "failed", "cancelled" };
    return s >= 0 && s < 5 ? n[s] : "?";
}

/* ---- small things -------------------------------------------------------------- */
static uint32_t rnd(sim *s, uint32_t n) {
    s->rng ^= s->rng << 13; s->rng ^= s->rng >> 17; s->rng ^= s->rng << 5;
    return n ? s->rng % n : 0;
}

static int64_t wall(const sim *s) { return s->wall0 + s->t; }

static void copy(char *dst, size_t n, const char *src) {
    size_t i = 0;
    for (; src && src[i] && i + 1 < n; i++) dst[i] = src[i];
    dst[i] = 0;
}

static int project_index(const char *name) {
    for (int i = 0; i < NPROJ; i++) if (!strcmp(PROJECTS[i].name, name)) return i;
    return -1;
}

static int stage_index(int p, const char *stage) {
    for (int i = 0; i < 3 && PROJECTS[p].stage[i]; i++) if (!strcmp(PROJECTS[p].stage[i], stage)) return i;
    return 0;
}

static hxcc_node *node_by_id(sim *s, int id) {
    for (int i = 0; i < s->base.view.nnodes; i++) if (s->base.view.nodes[i].id == id) return &s->base.view.nodes[i];
    return NULL;
}

static int job_slot(sim *s, int id) {
    for (int i = 0; i < s->base.view.njobs; i++) if (s->base.view.jobs[i].id == id) return i;
    return -1;
}

static hxcc_schedule *sched_by_id(sim *s, int id) {
    for (int i = 0; i < s->base.view.nsched; i++) if (s->base.view.sched[i].id == id) return &s->base.view.sched[i];
    return NULL;
}

/* every word of need is a word of have */
static int has_labels(const char *have, const char *need) {
    while (*need) {
        while (*need == ' ') need++;
        size_t n = 0;
        while (need[n] && need[n] != ' ') n++;
        if (!n) break;
        int found = 0;
        for (const char *h = have; *h; ) {
            while (*h == ' ') h++;
            size_t m = 0;
            while (h[m] && h[m] != ' ') m++;
            if (m == n && !strncmp(h, need, n)) { found = 1; break; }
            h += m;
        }
        if (!found) return 0;
        need += n;
    }
    return 1;
}

static void logf_(sim *s, int slot, const char *fmt, ...) {
    joblog *l = &s->logs[slot];
    char *dst = l->line[(l->head + l->n) % LOG_LINES];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(dst, HXCC_LINE, fmt, ap);
    va_end(ap);
    if (l->n < LOG_LINES) l->n++; else l->head = (l->head + 1) % LOG_LINES;
}

static void changed(sim *s) { s->base.view.version++; }

/* ---- schedules ------------------------------------------------------------------ */
static void sched_next(sim *s, hxcc_schedule *c) {
    int64_t now = wall(s);
    if (c->kind == HXCC_SCHED_COMMIT) c->next = 0;
    else if (c->kind == HXCC_SCHED_EVERY) c->next = now + (int64_t)c->arg * 60000;
    else {
        int64_t at = now / DAY_MS * DAY_MS + (int64_t)c->arg * 60000;
        c->next = at > now ? at : at + DAY_MS;
    }
}

static hxcc_schedule *sched_add(sim *s, const char *proj, int kind, int arg, const char *text) {
    hxcc_view *v = &s->base.view;
    if (v->nsched >= HXCC_MAX_SCHED) return NULL;
    hxcc_schedule *c = &v->sched[v->nsched++];
    memset(c, 0, sizeof *c);
    c->id = s->next_sched++;
    c->enabled = 1;
    c->kind = kind;
    c->arg = arg;
    copy(c->project, sizeof c->project, proj);
    copy(c->text, sizeof c->text, text);
    sched_next(s, c);
    return c;
}

/* "project commit main" | "project nightly 03:30" | "project every 2h" (or 90m) */
static int sched_parse(sim *s, const char *in, char *err, int errlen) {
    char proj[64] = "", kind[64] = "", arg[64] = "";
    if (sscanf(in, "%63s %63s %63s", proj, kind, arg) < 2) {
        snprintf(err, (size_t)errlen, "write: project commit BRANCH | nightly HH:MM | every 2h");
        return -1;
    }
    if (project_index(proj) < 0) { snprintf(err, (size_t)errlen, "no project %s", proj); return -1; }
    if (!strcmp(kind, "commit")) return sched_add(s, proj, HXCC_SCHED_COMMIT, 0, arg[0] ? arg : "main") ? 0 : -1;
    if (!strcmp(kind, "nightly")) {
        int h = 0, m = 0;
        if (sscanf(arg, "%d:%d", &h, &m) != 2 || h < 0 || h > 23 || m < 0 || m > 59) {
            snprintf(err, (size_t)errlen, "nightly wants a time: HH:MM");
            return -1;
        }
        return sched_add(s, proj, HXCC_SCHED_NIGHTLY, h * 60 + m, "") ? 0 : -1;
    }
    if (!strcmp(kind, "every")) {
        char *end;
        long n = strtol(arg, &end, 10);
        long mins = *end == 'h' ? n * 60 : *end == 'm' ? n : -1;
        if (n <= 0 || mins < 5 || end[1] != 0) {      /* mins < 5 first: no unit leaves end at the NUL */
            snprintf(err, (size_t)errlen, "every wants hours or minutes: 2h, 90m (at least 5m)");
            return -1;
        }
        return sched_add(s, proj, HXCC_SCHED_EVERY, (int)mins, "") ? 0 : -1;
    }
    snprintf(err, (size_t)errlen, "%s: commit, nightly or every", kind);
    return -1;
}

/* ---- jobs ----------------------------------------------------------------------- */
static int job_new(sim *s) {
    hxcc_view *v = &s->base.view;
    if (v->njobs == HXCC_MAX_JOBS) {                 /* drop the oldest finished job */
        int i = 0;
        while (i < v->njobs && v->jobs[i].state <= HXCC_JOB_RUNNING) i++;
        if (i == v->njobs) return -1;
        int rest = v->njobs - i - 1;
        memmove(&v->jobs[i], &v->jobs[i + 1], sizeof v->jobs[0] * (size_t)rest);
        memmove(&s->logs[i], &s->logs[i + 1], sizeof s->logs[0] * (size_t)rest);
        memmove(&s->plan[i], &s->plan[i + 1], sizeof s->plan[0] * (size_t)rest);
        v->njobs--;
    }
    int slot = v->njobs++;
    memset(&v->jobs[slot], 0, sizeof v->jobs[slot]);
    memset(&s->logs[slot], 0, sizeof s->logs[slot]);
    memset(&s->plan[slot], 0, sizeof s->plan[slot]);
    return slot;
}

static void enqueue(sim *s, int p, int trigger, const char *rev, const char *author) {
    for (int st = 0; st < 3 && PROJECTS[p].stage[st]; st++) {
        int slot = job_new(s);
        if (slot < 0) return;
        hxcc_job *j = &s->base.view.jobs[slot];
        j->id = s->next_job++;
        j->state = HXCC_JOB_QUEUED;
        j->trigger = trigger;
        j->node = -1;
        j->tests = PROJECTS[p].tests;
        j->queued = wall(s);
        copy(j->project, sizeof j->project, PROJECTS[p].name);
        copy(j->stage, sizeof j->stage, PROJECTS[p].stage[st]);
        copy(j->rev, sizeof j->rev, rev);
        copy(j->author, sizeof j->author, author);
        logf_(s, slot, "queued: %s by %s at %s (%s)", hxcc_trigger_name(trigger), author, rev, PROJECTS[p].on[st]);
    }
    changed(s);
}

static void random_rev(sim *s, char *out) {
    snprintf(out, 8, "%07x", (unsigned)(rnd(s, 0x0fffffff)));
}

static void free_slot(sim *s, hxcc_job *j) {
    hxcc_node *n = node_by_id(s, j->node);
    if (n && n->busy > 0) n->busy--;
}

static void finish(sim *s, int slot) {
    hxcc_job *j = &s->base.view.jobs[slot];
    j->done = j->tests;
    j->ended = wall(s);
    j->state = j->failed ? HXCC_JOB_FAILED : HXCC_JOB_PASSED;
    free_slot(s, j);
    logf_(s, slot, "hxci: %d pass, %d fail, %d flaky: summary.json, junit.xml", j->tests - j->failed - j->flaky,
          j->failed, j->flaky);
    if (j->failed && j->trigger == HXCC_TRIG_COMMIT) {
        char who[HXCC_NAME], rev[12];                /* copies: gcc can't tell the members apart */
        copy(who, sizeof who, j->author);
        copy(rev, sizeof rev, j->rev);
        snprintf(j->suspect, sizeof j->suspect, "%s (%s)", who, rev);
        logf_(s, slot, "blame: one commit since the last pass: %s %s", j->rev, j->author);
    } else if (j->failed) {
        logf_(s, slot, "blame: several suspects; nobody named");
    }
    changed(s);
}

static void start(sim *s, int slot, hxcc_node *n) {
    hxcc_job *j = &s->base.view.jobs[slot];
    jobplan *pl = &s->plan[slot];
    int p = project_index(j->project);
    j->state = HXCC_JOB_RUNNING;
    j->node = n->id;
    j->started = wall(s);
    n->busy++;
    s->affinity[p][stage_index(p, j->stage)] = n->id;
    pl->t_start = s->t;
    pl->dur = 14000 + (int64_t)rnd(s, 30000);
    pl->nfail = rnd(s, 100) < 22 ? 1 + (int)rnd(s, 3) : 0;
    for (int i = 0; i < pl->nfail; i++) pl->fail_at[i] = (int)rnd(s, (uint32_t)j->tests);
    pl->flaky_at = rnd(s, 100) < 12 ? (int)rnd(s, (uint32_t)j->tests) : -1;
    logf_(s, slot, "lease: %s, epoch %d", n->name, ++s->epoch);
    logf_(s, slot, "checkout %s in work/%s", j->rev, j->project);
    logf_(s, slot, "build: ci/build.sh %s", j->stage);
    changed(s);
}

static int node_usable(sim *s, const hxcc_node *n) {
    if (n->role != HXCC_AGENT || n->state != HXCC_NODE_ONLINE || n->busy >= n->slots) return 0;
    for (const hxcc_node *p = node_by_id(s, n->parent); p; p = node_by_id(s, p->parent))
        if (p->state != HXCC_NODE_ONLINE) return 0;
    return 1;
}

static void schedule(sim *s) {
    hxcc_view *v = &s->base.view;
    for (;;) {                                       /* best queued job first: trigger, then age */
        int best = -1;
        for (int i = 0; i < v->njobs; i++) {
            hxcc_job *j = &v->jobs[i];
            if (j->state != HXCC_JOB_QUEUED || j->ended < 0) continue;
            if (best < 0 || j->trigger < v->jobs[best].trigger ||
                (j->trigger == v->jobs[best].trigger && j->queued < v->jobs[best].queued)) best = i;
        }
        if (best < 0) break;
        hxcc_job *j = &v->jobs[best];
        int p = project_index(j->project), st = stage_index(p, j->stage);
        hxcc_node *pick = NULL, *prev = node_by_id(s, s->affinity[p][st]);
        if (prev && node_usable(s, prev) && has_labels(prev->labels, PROJECTS[p].on[st])) pick = prev;
        for (int i = 0; !pick && i < v->nnodes; i++)
            if (node_usable(s, &v->nodes[i]) && has_labels(v->nodes[i].labels, PROJECTS[p].on[st])) pick = &v->nodes[i];
        if (!pick) { j->ended = -1; continue; }      /* no agent free for it this step */
        start(s, best, pick);
    }
    for (int i = 0; i < v->njobs; i++) if (v->jobs[i].ended < 0) v->jobs[i].ended = 0;
}

static void progress(sim *s) {
    hxcc_view *v = &s->base.view;
    for (int i = 0; i < v->njobs; i++) {
        hxcc_job *j = &v->jobs[i];
        jobplan *pl = &s->plan[i];
        if (j->state != HXCC_JOB_RUNNING) continue;
        int64_t el = s->t - pl->t_start, build = pl->dur / 4;
        if (el >= pl->dur) { finish(s, i); continue; }
        if (el < build) continue;
        if (pl->logged == 0 && j->done == 0)
            logf_(s, i, "hxci run --affected --temp work/%s/build --events events.jsonl", j->project);
        int done = (int)((el - build) * j->tests / (pl->dur - build));
        if (done <= j->done) continue;
        int p = project_index(j->project);
        for (int k = j->done; k < done; k++) {
            for (int f = 0; f < pl->nfail; f++)
                if (pl->fail_at[f] == k) {
                    j->failed++;
                    logf_(s, i, "FAIL  %s/case_%03d: assertion failed (exit 1)", PROJECTS[p].suite[k % 4], k);
                }
            if (pl->flaky_at == k) {
                j->flaky++;
                logf_(s, i, "RETRY %s/case_%03d: TIMEOUT, passed on attempt 2 (FLAKY)", PROJECTS[p].suite[k % 4], k);
            }
        }
        j->done = done;
        logf_(s, i, "[%d/%d] PASS  %s/case_%03d (%u ms)", done, j->tests, PROJECTS[p].suite[done % 4], done - 1,
              3 + rnd(s, 40));
        pl->logged = done;
        changed(s);
    }
}

static void triggers(sim *s) {
    hxcc_view *v = &s->base.view;
    if (s->t >= s->next_commit) {                    /* a commit lands on a project watched by commit */
        s->next_commit = s->t + 9000 + (int64_t)rnd(s, 22000);
        int n = 0, pick[HXCC_MAX_SCHED];
        for (int i = 0; i < v->nsched; i++)
            if (v->sched[i].enabled && v->sched[i].kind == HXCC_SCHED_COMMIT) pick[n++] = i;
        if (n) {
            int p = project_index(v->sched[pick[rnd(s, (uint32_t)n)]].project);
            char rev[8];
            random_rev(s, rev);
            if (p >= 0) enqueue(s, p, HXCC_TRIG_COMMIT, rev, AUTHORS[rnd(s, 6)]);
        }
    }
    for (int i = 0; i < v->nsched; i++) {
        hxcc_schedule *c = &v->sched[i];
        if (!c->enabled || c->kind == HXCC_SCHED_COMMIT || wall(s) < c->next) continue;
        int p = project_index(c->project);
        char rev[8];
        random_rev(s, rev);
        if (p >= 0) enqueue(s, p, c->kind == HXCC_SCHED_NIGHTLY ? HXCC_TRIG_NIGHTLY : HXCC_TRIG_EVERY, rev, "schedule");
        sched_next(s, c);
        changed(s);
    }
}

static void step(sim *s, int64_t dt) {
    s->t += dt;
    s->base.view.now = wall(s);
    triggers(s);
    schedule(s);
    progress(s);
    schedule(s);                                     /* slots freed by finished jobs */
}

/* ---- the link ------------------------------------------------------------------- */
static void sim_poll(hxcc_link *l, int64_t mono) {
    sim *s = (sim *)l;
    if (!s->started) { s->started = 1; s->mono0 = mono; }
    int64_t target = WARMUP_MS + (mono - s->mono0);
    if (target - s->t > 60000) s->t = target - 60000;   /* asleep for long: catch up a minute, not hours */
    while (s->t < target) step(s, target - s->t < STEP_MS ? target - s->t : STEP_MS);
}

static void requeue_from(sim *s, int node) {
    hxcc_view *v = &s->base.view;
    for (int i = 0; i < v->njobs; i++) {
        hxcc_job *j = &v->jobs[i];
        if (j->state != HXCC_JOB_RUNNING || j->node != node) continue;
        j->state = HXCC_JOB_QUEUED;
        j->node = -1;
        j->done = j->failed = j->flaky = 0;
        s->plan[i].logged = 0;
        logf_(s, i, "lease lost: node removed; back in the queue");
    }
}

static void drain_tree(sim *s, int id, int state) {
    hxcc_view *v = &s->base.view;
    hxcc_node *n = node_by_id(s, id);
    if (!n || n->state == HXCC_NODE_OFFLINE || n->state == HXCC_NODE_PENDING) return;
    n->state = state;
    for (int i = 0; i < v->nnodes; i++) if (v->nodes[i].parent == id) drain_tree(s, v->nodes[i].id, state);
}

static int sim_send(hxcc_link *l, const hxcc_cmd *c, char *err, int errlen) {
    sim *s = (sim *)l;
    hxcc_view *v = &l->view;
    hxcc_node *n = NULL;
    err[0] = 0;
    switch (c->kind) {
    case HXCC_CMD_RUN: {
        int p = project_index(c->text);
        if (p < 0) { snprintf(err, (size_t)errlen, "no project %s", c->text); return -1; }
        enqueue(s, p, HXCC_TRIG_MANUAL, "HEAD", "panel");
        schedule(s);
        return 0;
    }
    case HXCC_CMD_CANCEL: {
        int slot = job_slot(s, c->id);
        if (slot < 0) { snprintf(err, (size_t)errlen, "no job #%d", c->id); return -1; }
        hxcc_job *j = &v->jobs[slot];
        if (j->state > HXCC_JOB_RUNNING) { snprintf(err, (size_t)errlen, "#%d has finished", c->id); return -1; }
        if (j->state == HXCC_JOB_RUNNING) free_slot(s, j);
        j->state = HXCC_JOB_CANCELLED;
        j->ended = wall(s);
        logf_(s, slot, "cancelled from the command panel");
        schedule(s);
        changed(s);
        return 0;
    }
    case HXCC_CMD_DRAIN: case HXCC_CMD_RESUME:
        if (!(n = node_by_id(s, c->id)) || n->role == HXCC_ROOT) { snprintf(err, (size_t)errlen, "not a relay or agent"); return -1; }
        if (n->state == HXCC_NODE_PENDING || n->state == HXCC_NODE_OFFLINE) {
            snprintf(err, (size_t)errlen, "%s is %s", n->name, n->state == HXCC_NODE_PENDING ? "not enrolled" : "offline");
            return -1;
        }
        drain_tree(s, n->id, c->kind == HXCC_CMD_DRAIN ? HXCC_NODE_DRAINING : HXCC_NODE_ONLINE);
        schedule(s);
        changed(s);
        return 0;
    case HXCC_CMD_APPROVE:
        if (!(n = node_by_id(s, c->id)) || n->state != HXCC_NODE_PENDING) { snprintf(err, (size_t)errlen, "nothing to approve"); return -1; }
        n->state = HXCC_NODE_ONLINE;
        schedule(s);
        changed(s);
        return 0;
    case HXCC_CMD_REMOVE: {
        if (!(n = node_by_id(s, c->id)) || n->role == HXCC_ROOT) { snprintf(err, (size_t)errlen, "the root stays"); return -1; }
        for (int i = 0; i < v->nnodes; i++)
            if (v->nodes[i].parent == n->id) { snprintf(err, (size_t)errlen, "%s has children: remove them first", n->name); return -1; }
        int id = n->id;
        requeue_from(s, id);
        int i = (int)(n - v->nodes);
        memmove(&v->nodes[i], &v->nodes[i + 1], sizeof v->nodes[0] * (size_t)(v->nnodes - i - 1));
        v->nnodes--;
        schedule(s);
        changed(s);
        return 0;
    }
    case HXCC_CMD_SCHED_ENABLE: {
        hxcc_schedule *sc = sched_by_id(s, c->id);
        if (!sc) { snprintf(err, (size_t)errlen, "no schedule %d", c->id); return -1; }
        sc->enabled = c->arg != 0;
        if (sc->enabled) sched_next(s, sc);
        changed(s);
        return 0;
    }
    case HXCC_CMD_SCHED_ADD:
        if (sched_parse(s, c->text, err, errlen)) { if (!err[0]) snprintf(err, (size_t)errlen, "too many schedules"); return -1; }
        changed(s);
        return 0;
    case HXCC_CMD_SCHED_DELETE: {
        hxcc_schedule *sc = sched_by_id(s, c->id);
        if (!sc) { snprintf(err, (size_t)errlen, "no schedule %d", c->id); return -1; }
        int i = (int)(sc - v->sched);
        memmove(&v->sched[i], &v->sched[i + 1], sizeof v->sched[0] * (size_t)(v->nsched - i - 1));
        v->nsched--;
        changed(s);
        return 0;
    }
    }
    snprintf(err, (size_t)errlen, "unknown command %d", c->kind);
    return -1;
}

static int sim_log(hxcc_link *l, int job, const char **lines, int max) {
    sim *s = (sim *)l;
    int slot = job_slot(s, job);
    if (slot < 0) return 0;
    joblog *g = &s->logs[slot];
    int n = g->n < max ? g->n : max, skip = g->n - n;
    for (int i = 0; i < n; i++) lines[i] = g->line[(g->head + skip + i) % LOG_LINES];
    return n;
}

static void sim_close(hxcc_link *l) { free(l); }

static void node_add(sim *s, int id, int parent, int role, int state, int slots, const char *name, const char *host,
                     const char *labels) {
    hxcc_view *v = &s->base.view;
    hxcc_node *n = &v->nodes[v->nnodes++];
    memset(n, 0, sizeof *n);
    n->id = id; n->parent = parent; n->role = role; n->state = state; n->slots = slots;
    copy(n->name, sizeof n->name, name);
    copy(n->host, sizeof n->host, host);
    copy(n->labels, sizeof n->labels, labels);
}

hxcc_link *hxcc_sim_open(uint32_t seed, int64_t wall_ms) {
    sim *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    s->base.poll = sim_poll;
    s->base.send = sim_send;
    s->base.log = sim_log;
    s->base.close = sim_close;
    s->rng = seed ? seed : 1;
    s->wall0 = wall_ms - WARMUP_MS;
    s->next_job = 1;
    memset(s->affinity, 0xff, sizeof s->affinity);
    hxcc_view *v = &s->base.view;
    copy(v->root, sizeof v->root, "ci-root");
    copy(v->link, sizeof v->link, "simulated");
    v->up = 1;

    node_add(s, 0, -1, HXCC_ROOT, HXCC_NODE_ONLINE, 0, "ci-root", "ci-root", "");
    node_add(s, 1, 0, HXCC_AGENT, HXCC_NODE_ONLINE, 4, "linux01", "linux01", "linux asan gcc clang");
    node_add(s, 2, 0, HXCC_RELAY, HXCC_NODE_ONLINE, 0, "winfarm", "winfarm", "");
    node_add(s, 3, 2, HXCC_AGENT, HXCC_NODE_ONLINE, 2, "win01", "win01", "windows msvc mingw");
    node_add(s, 4, 2, HXCC_AGENT, HXCC_NODE_ONLINE, 2, "win02-a", "win02", "windows msvc");
    node_add(s, 5, 2, HXCC_AGENT, HXCC_NODE_ONLINE, 2, "win02-b", "win02", "windows mingw");
    node_add(s, 6, 0, HXCC_AGENT, HXCC_NODE_ONLINE, 2, "mac01", "mac01", "macos clang");
    node_add(s, 7, 0, HXCC_RELAY, HXCC_NODE_ONLINE, 0, "device-lab", "lab-gw", "");
    node_add(s, 8, 7, HXCC_AGENT, HXCC_NODE_ONLINE, 1, "pi-kms", "pi-zero2", "linux arm kms");
    node_add(s, 9, 7, HXCC_AGENT, HXCC_NODE_OFFLINE, 1, "devkit", "devkit", "linux arm");
    node_add(s, 10, 0, HXCC_AGENT, HXCC_NODE_PENDING, 4, "linux03", "linux03", "linux gcc");

    sched_add(s, "microgarbage", HXCC_SCHED_COMMIT, 0, "main");
    sched_add(s, "microgarbage", HXCC_SCHED_NIGHTLY, 2 * 60, "");
    sched_add(s, "hxui", HXCC_SCHED_COMMIT, 0, "main");
    sched_add(s, "hxci", HXCC_SCHED_COMMIT, 0, "main");
    sched_add(s, "hxide", HXCC_SCHED_COMMIT, 0, "main");
    sched_add(s, "hxql", HXCC_SCHED_EVERY, 4 * 60, "");
    sched_add(s, "hxmix", HXCC_SCHED_NIGHTLY, 3 * 60, "");

    s->next_commit = 2000;
    while (s->t < WARMUP_MS) step(s, STEP_MS);       /* five minutes of history */
    return &s->base;
}
