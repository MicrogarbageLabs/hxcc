/*
 * station.h - a node's configuration (hxcc.station, design §5.3) and a
 * project's pipeline (.hxcc, design §6).
 *
 *     # hxcc.station
 *     [station]
 *     name   = linux01
 *     slots  = 2                     jobs at once (default 1)
 *     labels = linux x86_64 asan
 *     shell  = sh                    what runs the steps (default sh)
 *     poll   = 60s                   how often repositories are fetched
 *     hxci   = /opt/hxci/hxci        used when a project has no `with = hxci`
 *     keep   = 200                   job folders kept (logs, results)
 *
 *     [project hxui]
 *     repo     = git https://github.com/MicrogarbageLabs/hxui.git
 *     branch   = main                default: the repository's own HEAD
 *     pipeline = .hxcc               in the repo (default), or
 *                                    file:pipelines/hxui.hxcc beside the station
 *
 * A pipeline:
 *
 *     name = hxui
 *     with = hxci                    sibling checkouts: projects of this station
 *     [trigger]
 *     commit   = main release-*      branches (globs)
 *     quiet    = 3m
 *     upstream = hxci
 *     nightly  = 02:00
 *     [stage linux]
 *     on      = linux
 *     after   = other-stage
 *     env     = NAME=value           repeats
 *     timeout = 60m
 *     run     = make test            steps, in order
 *     hxci    = run                  hxci's own step (§6.4)
 */
#ifndef HXCC_STATION_H
#define HXCC_STATION_H

#include <stddef.h>

#include "util.h"

typedef struct st_project
{
    char *name;
    char *vcs;           /* "git" */
    char *url;
    char *branch;        /* NULL: the repository's HEAD */
    char *pipeline;      /* ".hxcc" in the repo, or an absolute path when file: */
    int pipeline_file;   /* pipeline is a file beside the station */
} st_project;

typedef struct station
{
    char *dir;           /* the instance's folder: work/, jobs/, history */
    char *name;
    int slots;
    hx_vec labels;       /* char * */
    char *shell;
    char *hxci;          /* NULL: "hxci" from PATH, unless built from `with` */
    int poll_s;
    int keep;
    st_project *projects;
    int nprojects;
} station;

/*
 * Reads <dir>/hxcc.station and, with an instance, <dir>/instances/<name>/
 * hxcc.station over it (its keys win; a project of the same name replaces
 * the shared one). The instance's folder is where its files go; without an
 * instance it is dir. 0 on success, else -1 and why in err.
 */
int station_load(const char *dir, const char *instance, station *pst,
                 char *err, size_t errsize);
/* The same from the files' text (shared_text NULL: no hxcc.station; the
 * paths are only for messages and file: pipelines). */
int station_load_text(const char *dir, const char *instance,
                      const char *shared_text, const char *inst_text,
                      station *pst, char *err, size_t errsize);
void station_free(station *pst);
const st_project *station_project(const station *pst, const char *name);
int station_has_labels(const station *pst, const hx_vec *pwanted);

enum { STEP_RUN, STEP_HXCI };

typedef struct pl_step
{
    int kind;
    char *text;          /* the command, or hxci's arguments */
} pl_step;

typedef struct pl_stage
{
    char *name;
    hx_vec on;           /* labels */
    hx_vec after;        /* stage names */
    hx_vec env;          /* "NAME=value" */
    pl_step *steps;
    int nsteps;
    int timeout_s;
} pl_stage;

#define PL_MAX_TIMES 8

typedef struct pipeline
{
    char *name;
    hx_vec with;         /* project names */
    hx_vec commit;       /* branch globs; none: commits trigger nothing */
    hx_vec upstream;     /* project names */
    int quiet_s;
    int nightly[PL_MAX_TIMES];   /* minutes past midnight, local time */
    int nnightly;
    pl_stage *stages;
    int nstages;
} pipeline;

int pipeline_parse(const char *text, const char *path, pipeline *ppl,
                   char *err, size_t errsize);
void pipeline_free(pipeline *ppl);
int pipeline_stage(const pipeline *ppl, const char *name);

/* "90", "90s", "3m", "2h" -> seconds; -1 if it is none of those. */
int conf_duration(const char *text);

#endif
