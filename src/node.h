/*
 * node.h - one hxcc node, headless (design milestone 1): it watches its
 * projects' repositories, turns commits, upstream commits, nightly times
 * and manual requests into runs, queues their stages as jobs, and runs
 * them on its own slots.
 *
 * A run is one pipeline at one revision; a job is one of its stages. A
 * job is a list of shell actions run one after another, each a child
 * process the node checks on every tick: check out the project and its
 * `with` siblings (cloned from the node's mirrors), build hxci from the
 * sibling when a step needs it, then the stage's steps. Nothing blocks
 * except fetching from a remote, so one thread drives everything.
 *
 * Files, in the node's folder (design §4):
 *   repos/<project>.git     mirrors
 *   work/<project>/src/...  checkouts: the project and its siblings, side by side
 *   work/<project>/temp     hxci's --temp
 *   work/.hxci/<rev>/       hxci, built once per revision
 *   jobs/<id>/              job.log, hxci's summary-N.json, junit-N.xml, events-N.jsonl
 *   history.jsonl           one line per finished job (hxql, from its 1.0)
 *   heads                   the branches last seen, so a restart misses nothing
 */
#ifndef HXCC_NODE_H
#define HXCC_NODE_H

#include <stddef.h>

#include "nodeconf.h"

/* Triggers, in priority order (design §8). */
enum { TRIG_MANUAL, TRIG_COMMIT, TRIG_UPSTREAM, TRIG_NIGHTLY };

enum
{
    JOB_QUEUED,
    JOB_RUNNING,
    JOB_PASSED,
    JOB_FAILED,      /* a step failed, or tests did: the committer's (§11.1) */
    JOB_ERROR,       /* checkout, hxci's setup, no agent: the admins' */
    JOB_CANCELLED,
    JOB_SKIPPED      /* a stage it comes after did not pass */
};

const char *node_trigger_name(int trigger);
const char *node_state_name(int state);

typedef struct node node;

/* Takes the configuration (freed by node_close). verbose: print what happens. */
node *node_open(nodeconf *pst, int verbose, char *err, size_t errsize);
void node_close(node *pnode);
const nodeconf *node_conf(const node *pnode);

/* Prints a polled project: its branch, triggers and stages. 0 if its
 * pipeline reads. */
int node_describe(node *pnode, const char *project);

/*
 * Fetches a project and looks at its branches; with triggers, new commits
 * on watched branches become runs. 0 on success.
 */
int node_poll(node *pnode, const char *project, int triggers, char *err,
              size_t errsize);

/* Queues a run of a project's pipeline on a branch (NULL: the default
 * one). The run's id, or -1 with why in err. */
int node_queue(node *pnode, const char *project, const char *branch,
               int trigger, char *err, size_t errsize);

/*
 * One turn of the loop: start and check on jobs; with serving, also poll
 * projects that are due, and fire quiet periods and nightly times.
 */
void node_tick(node *pnode, int serving);

/* Whether a run is over, and if so its worst outcome (JOB_PASSED if all
 * passed). -1 while it goes. */
int node_run_result(const node *pnode, int run);

int node_busy(const node *pnode);

/* Kills what is running; those jobs end cancelled. */
void node_stop(node *pnode);

#endif
