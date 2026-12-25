/* ============================================================
 *  client.h -- what a client of the hxcc root sees, and what it can ask.
 *
 *  The command panel, the CLI and the shame board are clients (design
 *  §9.9). Each holds a view: a copy of the root's tree, schedules and
 *  jobs, kept current by the link. They change nothing themselves; they
 *  send commands, and the change comes back in the view.
 *
 *  The link is a small table of functions so that what is behind it can
 *  change: today hxcc_sim_open, a root simulated in-process with made-up
 *  agents and jobs; later the protocol over Noise to a real root, with
 *  the same view and the same commands.
 *
 *  C99. Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef HXCC_CLIENT_H
#define HXCC_CLIENT_H

#include <stdint.h>

#define HXCC_MAX_NODES 32
#define HXCC_MAX_SCHED 32
#define HXCC_MAX_JOBS  128
#define HXCC_NAME      24
#define HXCC_LINE      96

enum { HXCC_ROOT, HXCC_RELAY, HXCC_AGENT };

enum {
    HXCC_NODE_ONLINE,
    HXCC_NODE_DRAINING,      /* finishes what it has, takes nothing new */
    HXCC_NODE_OFFLINE,
    HXCC_NODE_PENDING        /* asked to enroll; waits for an admin */
};

enum { HXCC_JOB_QUEUED, HXCC_JOB_RUNNING, HXCC_JOB_PASSED, HXCC_JOB_FAILED, HXCC_JOB_CANCELLED };

/* Triggers, in priority order (design §8). */
enum { HXCC_TRIG_MANUAL, HXCC_TRIG_COMMIT, HXCC_TRIG_UPSTREAM, HXCC_TRIG_NIGHTLY, HXCC_TRIG_EVERY };

/* Schedule kinds: commit (text: the branch), nightly (arg: minutes past
 * midnight, the root's clock), every (arg: minutes). */
enum { HXCC_SCHED_COMMIT, HXCC_SCHED_NIGHTLY, HXCC_SCHED_EVERY };

typedef struct {
    int  id, parent;                 /* parent -1: the root */
    int  role, state;
    int  slots, busy;                /* jobs at once; running now (agents) */
    char name[HXCC_NAME];
    char host[32];
    char labels[48];                 /* space-separated */
} hxcc_node;

typedef struct {
    int     id, enabled, kind, arg;
    char    project[HXCC_NAME];
    char    text[32];                /* the branch, for commit */
    int64_t next;                    /* wall ms of the next run; 0: on commit */
} hxcc_schedule;

typedef struct {
    int     id, state, trigger;
    int     node;                    /* node id once leased, else -1 */
    int     tests, done, failed, flaky;
    char    project[HXCC_NAME], stage[16];
    char    rev[12], author[HXCC_NAME];
    char    suspect[48];             /* who broke it, when one commit explains it (design §11.2) */
    int64_t queued, started, ended;  /* wall ms */
} hxcc_job;

typedef struct {
    char     root[HXCC_NAME];        /* the root's name */
    char     link[32];               /* what the link is: "simulated", "noise ik", ... */
    int      up;                     /* connected */
    int64_t  now;                    /* the root's clock, wall ms */
    uint32_t version;                /* goes up whenever anything below changes */
    int           nnodes, nsched, njobs;
    hxcc_node     nodes[HXCC_MAX_NODES];
    hxcc_schedule sched[HXCC_MAX_SCHED];
    hxcc_job      jobs[HXCC_MAX_JOBS];   /* oldest first; finished ones are dropped when full */
} hxcc_view;

enum {
    HXCC_CMD_RUN,           /* text: project; runs every stage now, as manual */
    HXCC_CMD_CANCEL,        /* id: job */
    HXCC_CMD_DRAIN,         /* id: node (a relay drains everything under it) */
    HXCC_CMD_RESUME,        /* id: node */
    HXCC_CMD_APPROVE,       /* id: a pending node */
    HXCC_CMD_REMOVE,        /* id: node; its leases go back to the queue */
    HXCC_CMD_SCHED_ENABLE,  /* id: schedule, arg: 0 or 1 */
    HXCC_CMD_SCHED_ADD,     /* text: "project commit main", "project nightly 03:30", "project every 2h" */
    HXCC_CMD_SCHED_DELETE   /* id: schedule */
};

typedef struct {
    int  kind, id, arg;
    char text[64];
} hxcc_cmd;

typedef struct hxcc_link hxcc_link;
struct hxcc_link {
    hxcc_view view;
    /* Bring the view up to date. mono_ms: a monotonic clock. */
    void (*poll)(hxcc_link *l, int64_t mono_ms);
    /* 0 if the root took it; else -1 and why in err. */
    int  (*send)(hxcc_link *l, const hxcc_cmd *c, char *err, int errlen);
    /* The last lines of a job's log, oldest first: how many were set. */
    int  (*log)(hxcc_link *l, int job, const char **lines, int max);
    void (*close)(hxcc_link *l);
};

/* A root simulated in-process: a tree of made-up relays and agents,
 * commits arriving, nightly and periodic schedules, jobs that pass and
 * fail. seed makes it repeatable; wall_ms is the clock it starts at. It
 * has already run for five minutes when it opens, so there is history. */
hxcc_link *hxcc_sim_open(uint32_t seed, int64_t wall_ms);

const char *hxcc_trigger_name(int trigger);
const char *hxcc_job_state_name(int state);

#endif /* HXCC_CLIENT_H */
