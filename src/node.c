/* node.c - one hxcc node, headless; see node.h. */
#include "node.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "conf.h"
#include "glob.h"
#include "json.h"
#include "plat.h"
#include "vcs.h"

#define NODE_KEEP_RUNS 64      /* finished runs kept in memory */
#define NODE_MAX_FAILURES 20   /* failing test ids kept per job */

enum { ACT_CHECKOUT, ACT_BUILD_HXCI, ACT_RUN, ACT_HXCI };

typedef struct nact
{
    int kind;
    int step;            /* the stage's step (ACT_RUN, ACT_HXCI) */
    int sib;             /* which checkout: -1 the project, else a `with` */
    char *title;
} nact;

typedef struct npend
{
    char *branch;
    char from[VCS_REV];  /* the branch's revision before the batch */
    double due;          /* monotonic ms */
} npend;

typedef struct nproject
{
    const st_project *cfg;
    char *mirror;
    char *work;
    char *branch;        /* the default branch, once known */
    pipeline pl;         /* the default branch's: its triggers */
    int have_pl;
    hx_vec heads;        /* vcs_head *, as last seen */
    int known;           /* heads have been seen (or loaded) */
    double next_poll;
    hx_vec pend;         /* npend *: commits waiting out the quiet period */
    long nightly_key;    /* the minute a nightly run last fired */
    int work_run;        /* the run whose jobs last used work/ */
} nproject;

struct njob;

typedef struct nrun
{
    int id;
    int project;
    int trigger;
    char *branch;
    char rev[VCS_REV];
    char **sib_rev;      /* per `with`: a revision, or a ref to resolve */
    pipeline pl;
    hx_vec commits;      /* vcs_commit *: what's new since the branch was last seen */
    struct njob **jv;    /* its jobs, one per stage */
    int count;
    int done;
} nrun;

typedef struct njob
{
    int id;
    nrun *run;
    int stage;
    int state;
    char *why;
    nact *acts;
    int nacts;
    int act;
    plat_proc *proc;
    double act_started;
    double deadline;
    char *dir;
    int tests, failed, flaky;
    hx_vec failures;
    char *suspects;
    int clean;           /* the first of its run in work/: start clean */
    double queued, started, ended;   /* wall ms */
} njob;

typedef struct nkv
{
    char *key;
    char *value;
} nkv;

struct node
{
    station st;
    int verbose;
    char *tmp;           /* a scratch file for programs' output */
    char *jobs_dir;
    char *history;
    char *heads_path;
    nproject *projects;
    int nprojects;
    hx_vec runs;         /* nrun * */
    hx_vec jobs;         /* njob * */
    int next_run;
    int next_job;
    hx_vec green;        /* nkv: "project/stage" -> the last revision that passed */
    hx_vec last;         /* nkv: "project/stage/branch" -> the last state */
};

const char *node_trigger_name(int trigger)
{
    static const char *const names[] = { "manual", "commit", "upstream",
                                         "nightly" };

    return trigger >= 0 && trigger <= TRIG_NIGHTLY ? names[trigger] : "?";
}

const char *node_state_name(int state)
{
    static const char *const names[] = { "queued", "running", "passed",
                                         "failed", "error",   "cancelled",
                                         "skipped" };

    return state >= 0 && state <= JOB_SKIPPED ? names[state] : "?";
}

static int node_final_(int state)
{
    return state >= JOB_PASSED;
}

/* -- small things -------------------------------------------------------- */

static void node_say_(const node *pnode, const char *fmt, ...)
    HX_PRINTF_(2, 3);

static void node_say_(const node *pnode, const char *fmt, ...)
{
    char stamp[16];
    time_t now = time(NULL);
    struct tm *ptm = localtime(&now);
    va_list args;

    if (!pnode->verbose)
        return;
    if (!ptm || strftime(stamp, sizeof stamp, "%H:%M:%S", ptm) == 0)
        strcpy(stamp, "--:--:--");
    printf("hxcc: %s ", stamp);
    va_start(args, fmt);
    vprintf(fmt, args);
    va_end(args);
    putchar('\n');
    fflush(stdout);
}

static const char *nkv_get_(const hx_vec *pmap, const char *key)
{
    int i;

    for (i = 0; i < pmap->count; i++)
    {
        if (strcmp(((nkv *)pmap->items[i])->key, key) == 0)
            return ((nkv *)pmap->items[i])->value;
    }
    return NULL;
}

static void nkv_set_(hx_vec *pmap, const char *key, const char *value)
{
    nkv *pkv;
    int i;

    for (i = 0; i < pmap->count; i++)
    {
        pkv = (nkv *)pmap->items[i];
        if (strcmp(pkv->key, key) == 0)
        {
            free(pkv->value);
            pkv->value = hx_strdup(value);
            return;
        }
    }
    pkv = (nkv *)hx_calloc(1, sizeof *pkv);
    pkv->key = hx_strdup(key);
    pkv->value = hx_strdup(value);
    hx_vec_push(pmap, pkv);
}

static void nkv_free_(hx_vec *pmap)
{
    int i;

    for (i = 0; i < pmap->count; i++)
    {
        free(((nkv *)pmap->items[i])->key);
        free(((nkv *)pmap->items[i])->value);
    }
    hx_vec_free(pmap);
}

static const vcs_head *node_head_(const nproject *pp, const char *branch)
{
    int i;

    for (i = 0; i < pp->heads.count; i++)
    {
        if (strcmp(((vcs_head *)pp->heads.items[i])->branch, branch) == 0)
            return (const vcs_head *)pp->heads.items[i];
    }
    return NULL;
}

static int node_project_(const node *pnode, const char *name)
{
    int i;

    for (i = 0; i < pnode->nprojects; i++)
    {
        if (strcmp(pnode->projects[i].cfg->name, name) == 0)
            return i;
    }
    return -1;
}

static const char *node_short_(const char *rev)
{
    static char buf[4][8];
    static int which;
    char *p = buf[which++ & 3];

    snprintf(p, 8, "%.7s", rev ? rev : "");
    return p;
}

static void node_write_atomic_(const char *path, const char *text)
{
    char *ptmp = hx_printf("%s.tmp", path);

    if (hx_write_file(ptmp, text) == 0)
        plat_replace(ptmp, path);
    free(ptmp);
}

/* -- history and heads --------------------------------------------------- */

static void node_load_history_(node *pnode)
{
    char *text = hx_read_file(pnode->history, NULL);
    hx_vec lines = { 0 };
    hx_json *pdoc;
    const char *pproject;
    const char *pstage;
    const char *pbranch;
    const char *pstate;
    const char *prev;
    char *pkey;
    char err[128];
    int id;
    int i;

    if (!text)
        return;
    hx_split_lines(text, &lines);
    free(text);
    for (i = 0; i < lines.count; i++)
    {
        pdoc = hx_json_parse((char *)lines.items[i], err, sizeof err);
        if (!pdoc)
            continue;
        id = (int)hx_json_num(pdoc, "job", 0);
        if (id >= pnode->next_job)
            pnode->next_job = id + 1;
        id = (int)hx_json_num(pdoc, "run", 0);
        if (id >= pnode->next_run)
            pnode->next_run = id + 1;
        pproject = hx_json_str(pdoc, "project");
        pstage = hx_json_str(pdoc, "stage");
        pbranch = hx_json_str(pdoc, "branch");
        pstate = hx_json_str(pdoc, "state");
        prev = hx_json_str(pdoc, "rev");
        if (pproject && pstage && pbranch && pstate && prev)
        {
            pkey = hx_printf("%s/%s/%s", pproject, pstage, pbranch);
            nkv_set_(&pnode->last, pkey, pstate);
            free(pkey);
            if (strcmp(pstate, "passed") == 0)
            {
                pkey = hx_printf("%s/%s", pproject, pstage);
                nkv_set_(&pnode->green, pkey, prev);
                free(pkey);
            }
        }
        hx_json_free(pdoc);
    }
    hx_vec_free(&lines);
}


/* "project branch rev" per line: branch names hold no spaces in git. */
static void node_load_heads_(node *pnode)
{
    char *text = hx_read_file(pnode->heads_path, NULL);
    hx_vec lines = { 0 };
    hx_vec words = { 0 };
    vcs_head *phead;
    nproject *pp;
    int project;
    int i;

    if (!text)
        return;
    hx_split_lines(text, &lines);
    free(text);
    for (i = 0; i < lines.count; i++)
    {
        conf_words((char *)lines.items[i], &words);
        project = words.count == 3 ? node_project_(pnode, (char *)words.items[0])
                                   : -1;
        if (project >= 0 && vcs_is_rev((char *)words.items[2],
                                       strlen((char *)words.items[2])))
        {
            pp = &pnode->projects[project];
            phead = (vcs_head *)hx_calloc(1, sizeof *phead);
            phead->branch = hx_strdup((char *)words.items[1]);
            snprintf(phead->rev, sizeof phead->rev, "%s",
                     (char *)words.items[2]);
            hx_vec_push(&pp->heads, phead);
            pp->known = 1;
        }
        hx_vec_free(&words);
    }
    hx_vec_free(&lines);
}

static void node_save_heads_(const node *pnode)
{
    const nproject *pp;
    const vcs_head *phead;
    hx_buf buf = { 0 };
    int i;
    int k;

    hx_buf_add(&buf, "");
    for (i = 0; i < pnode->nprojects; i++)
    {
        pp = &pnode->projects[i];
        for (k = 0; k < pp->heads.count; k++)
        {
            phead = (const vcs_head *)pp->heads.items[k];
            hx_buf_addf(&buf, "%s %s %s\n", pp->cfg->name, phead->branch,
                        phead->rev);
        }
    }
    node_write_atomic_(pnode->heads_path, buf.data);
    hx_buf_free(&buf);
}

static void node_record_(node *pnode, const njob *pjob)
{
    const nrun *prun = pjob->run;
    const nproject *pp = &pnode->projects[prun->project];
    const pl_stage *pstage = &prun->pl.stages[pjob->stage];
    const vcs_commit *pc;
    hx_buf buf = { 0 };
    FILE *pfile;
    char *pkey;
    int i;

    hx_buf_addf(&buf, "{\"job\":%d,\"run\":%d,\"project\":", pjob->id,
                prun->id);
    hx_json_buf_str(&buf, pp->cfg->name);
    hx_buf_add(&buf, ",\"stage\":");
    hx_json_buf_str(&buf, pstage->name);
    hx_buf_add(&buf, ",\"node\":");
    hx_json_buf_str(&buf, pnode->st.name);
    hx_buf_addf(&buf, ",\"trigger\":\"%s\",\"branch\":",
                node_trigger_name(prun->trigger));
    hx_json_buf_str(&buf, prun->branch);
    hx_buf_addf(&buf, ",\"rev\":\"%s\",\"state\":\"%s\",\"why\":", prun->rev,
                node_state_name(pjob->state));
    hx_json_buf_str(&buf, pjob->why);
    hx_buf_addf(&buf, ",\"tests\":%d,\"failed\":%d,\"flaky\":%d,\"failures\":[",
                pjob->tests, pjob->failed, pjob->flaky);
    for (i = 0; i < pjob->failures.count; i++)
    {
        if (i)
            hx_buf_add(&buf, ",");
        hx_json_buf_str(&buf, (char *)pjob->failures.items[i]);
    }
    hx_buf_add(&buf, "],\"suspects\":");
    hx_json_buf_str(&buf, pjob->suspects);
    hx_buf_add(&buf, ",\"commits\":[");
    for (i = 0; i < prun->commits.count; i++)
    {
        pc = (const vcs_commit *)prun->commits.items[i];
        hx_buf_addf(&buf, "%s{\"rev\":\"%s\",\"email\":", i ? "," : "",
                    pc->rev);
        hx_json_buf_str(&buf, pc->email);
        hx_buf_add(&buf, ",\"subject\":");
        hx_json_buf_str(&buf, pc->subject);
        hx_buf_add(&buf, "}");
    }
    /* Whole milliseconds since 1970 fit a double exactly; %.0f avoids %lld. */
    hx_buf_addf(&buf, "],\"queued\":%.0f,\"started\":%.0f,\"ended\":%.0f}\n",
                pjob->queued, pjob->started, pjob->ended);
    pfile = plat_fopen(pnode->history, "ab");
    if (pfile)
    {
        fputs(buf.data, pfile);
        fclose(pfile);
    }
    hx_buf_free(&buf);

    pkey = hx_printf("%s/%s/%s", pp->cfg->name, pstage->name, prun->branch);
    nkv_set_(&pnode->last, pkey, node_state_name(pjob->state));
    free(pkey);
    if (pjob->state == JOB_PASSED)
    {
        pkey = hx_printf("%s/%s", pp->cfg->name, pstage->name);
        nkv_set_(&pnode->green, pkey, prun->rev);
        free(pkey);
    }
}

/* Job folders beyond the station's keep =, oldest first, go. */
static int node_trim_fn_(const char *name, int is_dir, void *puser)
{
    hx_vec *pids = (hx_vec *)puser;
    int *pid;

    if (is_dir && name[0] >= '1' && name[0] <= '9')
    {
        pid = (int *)hx_malloc(sizeof *pid);
        *pid = atoi(name);
        hx_vec_push(pids, pid);
    }
    return 1;
}

static int node_int_cmp_(const void *pa, const void *pb)
{
    int a = **(int *const *)pa;
    int b = **(int *const *)pb;

    return a < b ? -1 : a > b;
}

static void node_trim_jobs_(const node *pnode)
{
    hx_vec ids = { 0 };
    char name[16];
    char *ppath;
    int i;

    plat_list_dir(pnode->jobs_dir, node_trim_fn_, &ids);
    if (ids.count > pnode->st.keep)
    {
        qsort(ids.items, (size_t)ids.count, sizeof ids.items[0],
              node_int_cmp_);
        for (i = 0; i < ids.count - pnode->st.keep; i++)
        {
            snprintf(name, sizeof name, "%d", *(int *)ids.items[i]);
            ppath = hx_path_join(pnode->jobs_dir, name);
            plat_rmtree(ppath);
            free(ppath);
        }
    }
    hx_vec_free(&ids);
}

/* -- open and close ------------------------------------------------------ */

node *node_open(station *pst, int verbose, char *err, size_t errsize)
{
    node *pnode = (node *)hx_calloc(1, sizeof *pnode);
    nproject *pp;
    char *prepos;
    char *pwork;
    char *pname;
    int i;

    pnode->st = *pst;
    memset(pst, 0, sizeof *pst);
    pnode->verbose = verbose;
    pnode->next_run = 1;
    pnode->next_job = 1;
    if (plat_mkdirs(pnode->st.dir) != 0)
    {
        snprintf(err, errsize, "cannot create %s", pnode->st.dir);
        node_close(pnode);
        return NULL;
    }
    pnode->tmp = hx_path_join(pnode->st.dir, "tmp.out");
    pnode->jobs_dir = hx_path_join(pnode->st.dir, "jobs");
    pnode->history = hx_path_join(pnode->st.dir, "history.jsonl");
    pnode->heads_path = hx_path_join(pnode->st.dir, "heads");
    prepos = hx_path_join(pnode->st.dir, "repos");
    pwork = hx_path_join(pnode->st.dir, "work");
    pnode->nprojects = pnode->st.nprojects;
    pnode->projects = (nproject *)hx_calloc((size_t)pnode->nprojects + 1,
                                            sizeof *pnode->projects);
    for (i = 0; i < pnode->nprojects; i++)
    {
        pp = &pnode->projects[i];
        pp->cfg = &pnode->st.projects[i];
        pname = hx_printf("%s.git", pp->cfg->name);
        pp->mirror = hx_path_join(prepos, pname);
        free(pname);
        pp->work = hx_path_join(pwork, pp->cfg->name);
        pp->nightly_key = -1;
        /* Spread the first polls over a few seconds. */
        pp->next_poll = plat_now_ms() + 250.0 * i;
    }
    free(prepos);
    free(pwork);
    plat_mkdirs(pnode->jobs_dir);
    node_load_history_(pnode);
    node_load_heads_(pnode);

    for (i = 0; i < pnode->nprojects; i++)
    {
        pp = &pnode->projects[i];
        if (pp->cfg->pipeline_file && !plat_is_file(pp->cfg->pipeline))
        {
            snprintf(err, errsize, "[project %s]: no pipeline file %s",
                     pp->cfg->name, pp->cfg->pipeline);
            node_close(pnode);
            return NULL;
        }
    }
    return pnode;
}

static void node_free_run_(nrun *prun)
{
    int i;

    free(prun->branch);
    for (i = 0; prun->sib_rev && i < prun->pl.with.count; i++)
        free(prun->sib_rev[i]);
    free(prun->sib_rev);
    pipeline_free(&prun->pl);
    vcs_commits_free(&prun->commits);
    free(prun->jv);
    free(prun);
}

static void node_free_job_(njob *pjob)
{
    int i;

    if (pjob->proc)
    {
        plat_exit ex;

        plat_kill(pjob->proc);
        plat_wait(pjob->proc, -1, &ex);
        plat_proc_free(pjob->proc);
    }
    for (i = 0; i < pjob->nacts; i++)
        free(pjob->acts[i].title);
    free(pjob->acts);
    free(pjob->why);
    free(pjob->dir);
    free(pjob->suspects);
    hx_vec_free(&pjob->failures);
    free(pjob);
}

void node_close(node *pnode)
{
    nproject *pp;
    int i;
    int k;

    if (!pnode)
        return;
    for (i = 0; i < pnode->jobs.count; i++)
        node_free_job_((njob *)pnode->jobs.items[i]);
    free(pnode->jobs.items);
    for (i = 0; i < pnode->runs.count; i++)
        node_free_run_((nrun *)pnode->runs.items[i]);
    free(pnode->runs.items);
    for (i = 0; i < pnode->nprojects; i++)
    {
        pp = &pnode->projects[i];
        free(pp->mirror);
        free(pp->work);
        free(pp->branch);
        if (pp->have_pl)
            pipeline_free(&pp->pl);
        vcs_heads_free(&pp->heads);
        for (k = 0; k < pp->pend.count; k++)
            free(((npend *)pp->pend.items[k])->branch);
        hx_vec_free(&pp->pend);
    }
    free(pnode->projects);
    nkv_free_(&pnode->green);
    nkv_free_(&pnode->last);
    free(pnode->tmp);
    free(pnode->jobs_dir);
    free(pnode->history);
    free(pnode->heads_path);
    station_free(&pnode->st);
    free(pnode);
}

/* -- pipelines, polling and queueing ------------------------------------- */

/* A project's pipeline at a revision, checked against the station. */
static int node_pipeline_(node *pnode, const nproject *pp, const char *rev,
                          pipeline *ppl, char *err, size_t errsize)
{
    char *text;
    char *pwhere;
    const char *pname;
    int rc;
    int i;

    if (pp->cfg->pipeline_file)
    {
        text = hx_read_file(pp->cfg->pipeline, NULL);
        pwhere = hx_strdup(pp->cfg->pipeline);
    }
    else
    {
        text = vcs_show(pp->mirror, rev, pp->cfg->pipeline, pnode->tmp);
        pwhere = hx_printf("%s:%s@%s", pp->cfg->name, pp->cfg->pipeline,
                           node_short_(rev));
    }
    if (!text)
    {
        snprintf(err, errsize, "no pipeline: %s is missing", pwhere);
        free(pwhere);
        return -2;
    }
    rc = pipeline_parse(text, pwhere, ppl, err, errsize);
    free(text);
    for (i = 0; rc == 0 && i < ppl->with.count + ppl->upstream.count; i++)
    {
        pname = i < ppl->with.count
                    ? (const char *)ppl->with.items[i]
                    : (const char *)ppl->upstream.items[i - ppl->with.count];
        if (node_project_(pnode, pname) < 0 ||
            strcmp(pname, pp->cfg->name) == 0)
        {
            snprintf(err, errsize, "%s: %s = %s: not another [project] of "
                                   "this station",
                     pwhere, i < ppl->with.count ? "with" : "upstream",
                     pname);
            pipeline_free(ppl);
            rc = -1;
        }
    }
    free(pwhere);
    return rc;
}

static int node_matches_(const hx_vec *pglobs, const char *branch)
{
    int i;

    for (i = 0; i < pglobs->count; i++)
    {
        if (hx_glob_match((const char *)pglobs->items[i], branch, 0))
            return 1;
    }
    return 0;
}

static int node_queue_(node *pnode, int project, const char *branch,
                       int trigger, const char *from, char *err,
                       size_t errsize);

static void node_pend_(nproject *pp, const char *branch, const char *from)
{
    npend *ppend;
    double due = plat_now_ms() + 1000.0 * pp->pl.quiet_s;
    int i;

    for (i = 0; i < pp->pend.count; i++)
    {
        ppend = (npend *)pp->pend.items[i];
        if (strcmp(ppend->branch, branch) == 0)
        {
            ppend->due = due;    /* a later commit restarts the wait */
            return;
        }
    }
    ppend = (npend *)hx_calloc(1, sizeof *ppend);
    ppend->branch = hx_strdup(branch);
    snprintf(ppend->from, sizeof ppend->from, "%s", from ? from : "");
    ppend->due = due;
    hx_vec_push(&pp->pend, ppend);
}

int node_poll(node *pnode, const char *project, int triggers, char *err,
              size_t errsize)
{
    int index = node_project_(pnode, project);
    nproject *pp;
    nproject *pq;
    hx_vec heads = { 0 };
    const vcs_head *pnew;
    const vcs_head *pold;
    const vcs_head *pdef;
    const vcs_head *pdef_old;
    pipeline pl;
    char why[512];
    int rc;
    int i;
    int k;

    if (index < 0)
    {
        snprintf(err, errsize, "no project %s in the station", project);
        return -1;
    }
    pp = &pnode->projects[index];
    if (vcs_update(pp->cfg->url, pp->mirror, pnode->tmp, err, errsize) != 0)
        return -1;
    if (vcs_heads(pp->mirror, pnode->tmp, &heads) != 0)
    {
        snprintf(err, errsize, "%s: cannot list the mirror's branches",
                 project);
        return -1;
    }
    if (!pp->branch)
    {
        pp->branch = pp->cfg->branch
                         ? hx_strdup(pp->cfg->branch)
                         : vcs_default_branch(pp->mirror, pnode->tmp);
        if (!pp->branch)
        {
            snprintf(err, errsize, "%s: no default branch; set branch = in "
                                   "its [project]",
                     project);
            vcs_heads_free(&heads);
            return -1;
        }
    }

    /* The default branch's pipeline says what triggers runs. */
    pdef = NULL;
    for (i = 0; i < heads.count; i++)
    {
        if (strcmp(((vcs_head *)heads.items[i])->branch, pp->branch) == 0)
            pdef = (const vcs_head *)heads.items[i];
    }
    pdef_old = node_head_(pp, pp->branch);
    if (pdef && (!pp->have_pl || !pdef_old ||
                 strcmp(pdef_old->rev, pdef->rev) != 0 ||
                 pp->cfg->pipeline_file))
    {
        rc = node_pipeline_(pnode, pp, pdef->rev, &pl, why, sizeof why);
        if (rc == 0)
        {
            if (pp->have_pl)
                pipeline_free(&pp->pl);
            pp->pl = pl;
            pp->have_pl = 1;
        }
        else if (rc == -1)    /* missing: a sibling only, nothing to say */
            node_say_(pnode, "%s: %s", project, why);
    }

    if (!pp->known)
        node_say_(pnode, "watching %s: %s at %s", project, pp->branch,
                  pdef ? node_short_(pdef->rev) : "(missing)");
    else if (triggers)
    {
        for (i = 0; i < heads.count; i++)
        {
            pnew = (const vcs_head *)heads.items[i];
            pold = node_head_(pp, pnew->branch);
            if (pold && strcmp(pold->rev, pnew->rev) == 0)
                continue;
            if (pp->have_pl && node_matches_(&pp->pl.commit, pnew->branch))
            {
                node_say_(pnode, "%s: %s moved to %s", project, pnew->branch,
                          node_short_(pnew->rev));
                node_pend_(pp, pnew->branch, pold ? pold->rev : NULL);
            }
            if (strcmp(pnew->branch, pp->branch) != 0)
                continue;
            /* Projects tested against this one run again (design §6.2). */
            for (k = 0; k < pnode->nprojects; k++)
            {
                pq = &pnode->projects[k];
                if (k == index || !pq->have_pl ||
                    !node_matches_(&pq->pl.upstream, project))
                    continue;
                if (node_queue_(pnode, k, NULL, TRIG_UPSTREAM, NULL, why,
                                sizeof why) < 0)
                    node_say_(pnode, "%s: %s", pq->cfg->name, why);
            }
        }
    }
    vcs_heads_free(&pp->heads);
    pp->heads = heads;
    pp->known = 1;
    node_save_heads_(pnode);
    return 0;
}

/* A queued run that a newer one of the same kind replaces (design §6.2). */
static void node_replace_(node *pnode, int project, const char *branch,
                          int trigger)
{
    nrun *prun;
    int i;
    int k;
    int untouched;

    for (i = 0; i < pnode->runs.count; i++)
    {
        prun = (nrun *)pnode->runs.items[i];
        if (prun->done || prun->project != project ||
            prun->trigger != trigger || strcmp(prun->branch, branch) != 0)
            continue;
        untouched = 1;
        for (k = 0; k < prun->count; k++)
        {
            if (prun->jv[k]->state != JOB_QUEUED)
                untouched = 0;
        }
        if (!untouched)
            continue;
        for (k = 0; k < prun->count; k++)
        {
            prun->jv[k]->state = JOB_CANCELLED;
            prun->jv[k]->why = hx_strdup("replaced by a newer run");
            prun->jv[k]->ended = plat_wall_ms();
        }
        prun->done = 1;
        node_say_(pnode, "run %d replaced by a newer one", prun->id);
    }
}

static int node_queue_(node *pnode, int project, const char *branch,
                       int trigger, const char *from, char *err,
                       size_t errsize)
{
    nproject *pp = &pnode->projects[project];
    const vcs_head *phead;
    const vcs_head *psib;
    nproject *pq;
    nrun *prun;
    njob *pjob;
    pipeline pl;
    int sib;
    int i;

    if ((!pp->known || !pp->branch) &&
        node_poll(pnode, pp->cfg->name, 0, err, errsize) != 0)
        return -1;
    if (!branch)
        branch = pp->branch;
    phead = node_head_(pp, branch);
    if (!phead)
    {
        snprintf(err, errsize, "%s has no branch %s", pp->cfg->name, branch);
        return -1;
    }
    if (node_pipeline_(pnode, pp, phead->rev, &pl, err, errsize) != 0)
        return -1;
    for (i = 0; i < pl.with.count; i++)
    {
        sib = node_project_(pnode, (const char *)pl.with.items[i]);
        /* A manual run takes the siblings as they are now. */
        if ((!pnode->projects[sib].known || !pnode->projects[sib].branch ||
             trigger == TRIG_MANUAL) &&
            node_poll(pnode, pnode->projects[sib].cfg->name, 0, err,
                      errsize) != 0)
        {
            pipeline_free(&pl);
            return -1;
        }
    }
    if (trigger == TRIG_COMMIT || trigger == TRIG_UPSTREAM)
        node_replace_(pnode, project, branch, trigger);

    prun = (nrun *)hx_calloc(1, sizeof *prun);
    prun->id = pnode->next_run++;
    prun->project = project;
    prun->trigger = trigger;
    prun->branch = hx_strdup(branch);
    memcpy(prun->rev, phead->rev, VCS_REV);
    prun->pl = pl;
    prun->sib_rev = (char **)hx_calloc((size_t)pl.with.count + 1,
                                       sizeof(char *));
    for (i = 0; i < pl.with.count; i++)
    {
        pq = &pnode->projects[node_project_(pnode,
                                            (const char *)pl.with.items[i])];
        psib = pq->branch ? node_head_(pq, pq->branch) : NULL;
        prun->sib_rev[i] = hx_strdup(psib ? psib->rev : "HEAD");
    }
    if (trigger == TRIG_COMMIT)
        vcs_log(pp->mirror, from && *from ? from : NULL, prun->rev,
                from && *from ? 50 : 1, pnode->tmp, &prun->commits);
    prun->count = pl.nstages;
    prun->jv = (njob **)hx_calloc((size_t)pl.nstages, sizeof(njob *));
    for (i = 0; i < pl.nstages; i++)
    {
        pjob = (njob *)hx_calloc(1, sizeof *pjob);
        pjob->id = pnode->next_job++;
        pjob->run = prun;
        pjob->stage = i;
        pjob->state = JOB_QUEUED;
        pjob->queued = plat_wall_ms();
        prun->jv[i] = pjob;
        hx_vec_push(&pnode->jobs, pjob);
    }
    hx_vec_push(&pnode->runs, prun);
    node_say_(pnode, "run %d queued: %s %s at %s (%s), %d stage%s", prun->id,
              pp->cfg->name, branch, node_short_(prun->rev),
              node_trigger_name(trigger), pl.nstages,
              pl.nstages == 1 ? "" : "s");
    return prun->id;
}

int node_queue(node *pnode, const char *project, const char *branch,
               int trigger, char *err, size_t errsize)
{
    int index = node_project_(pnode, project);

    if (index < 0)
    {
        snprintf(err, errsize, "no project %s in the station", project);
        return -1;
    }
    /* Asked for by hand: what the repository has now, not the last poll. */
    if (node_poll(pnode, project, 0, err, errsize) != 0)
        return -1;
    return node_queue_(pnode, index, branch, trigger, NULL, err, errsize);
}

/* -- running a job ------------------------------------------------------- */

/* Checks out one repository from its mirror at a revision, keeping what
 * git ignores (build output) so builds stay incremental. Untracked files
 * go when a new run starts; a run's later stages find what its earlier
 * ones left (on one node, that is how `take` is met). */
static const char node_checkout_sh_[] =
    "set -e\n"
    "if [ ! -d \"$HXCC_DIR/.git\" ]; then\n"
    "    rm -rf \"$HXCC_DIR\"\n"
    "    git clone --quiet --no-checkout \"$HXCC_URL\" \"$HXCC_DIR\"\n"
    "fi\n"
    "cd \"$HXCC_DIR\"\n"
    "git remote set-url origin \"$HXCC_URL\"\n"
    "git fetch --quiet --prune --force origin "
    "'+refs/heads/*:refs/remotes/origin/*'\n"
    "git -c advice.detachedHead=false checkout --quiet --force "
    "\"$HXCC_CO_REV\"\n"
    "if [ \"$HXCC_CLEAN\" = 1 ]; then git clean -fdq; fi\n"
    "git rev-parse HEAD > \"$HXCC_JOB/rev.$HXCC_CO_NAME\"\n"
    "echo \"$HXCC_CO_NAME at $(git rev-parse HEAD)\"\n";

/* hxci from the sibling checkout, once per revision (design §6.4), as the
 * projects' workflows build it: every source but the other platform's. */
static const char node_build_hxci_sh_[] =
    "set -e\n"
    "cd \"$HXCC_DIR\"\n"
    "rev=$(git rev-parse HEAD)\n"
    "case \"$(uname -s)\" in\n"
    "    MINGW*|MSYS*) skip=plat_posix.c; exe=hxci.exe; libs= ;;\n"
    "    *) skip=plat_win32.c; exe=hxci; libs=-pthread ;;\n"
    "esac\n"
    "out=\"$HXCC_HXCI_CACHE/$rev\"\n"
    "if [ -f \"$out/$exe\" ]; then\n"
    "    echo \"hxci $rev, built before\"\n"
    "else\n"
    "    echo \"building hxci $rev\"\n"
    "    rm -rf \"$out.tmp\"\n"
    "    mkdir -p \"$out.tmp\"\n"
    "    ${CC:-cc} -std=c99 -O2 -Iinclude -o \"$out.tmp/$exe\" "
    "$(ls src/*.c | grep -v \"$skip\") $libs\n"
    "    rm -rf \"$out\"\n"
    "    mv \"$out.tmp\" \"$out\"\n"
    "fi\n"
    "printf '%s\\n' \"$out/$exe\" > \"$HXCC_JOB/hxci.path\"\n";

/* hxci with what hxcc adds (design §6.4); the step's own arguments follow. */
static const char node_hxci_sh_[] =
    "cd \"$HXCC_SRC\" || exit 2\n"
    "mkdir -p \"$HXCC_TEMP\"\n"
    "set --\n"
    "if [ \"$HXCC_TRIGGER\" = nightly ]; then\n"
    "    set -- --no-cache --strict\n"
    "elif [ \"$HXCC_TRIGGER\" = commit ] && [ -n \"$HXCC_SINCE\" ] &&\n"
    "     git cat-file -e \"$HXCC_SINCE^{commit}\" 2>/dev/null; then\n"
    "    set -- --affected --since \"$HXCC_SINCE\"\n"
    "fi\n"
    "echo \"hxci $* $HXCC_ARGS\"\n"
    "\"$HXCC_HXCI\" --temp \"$HXCC_TEMP\" --junit \"$HXCC_JOB/junit-$HXCC_N.xml\" "
    "--events \"$HXCC_JOB/events-$HXCC_N.jsonl\" --json \"$@\" ";

static void node_build_acts_(const node *pnode, njob *pjob)
{
    const nrun *prun = pjob->run;
    const pl_stage *pstage = &prun->pl.stages[pjob->stage];
    nact *pact;
    int build = -1;
    int hxci_steps = 0;
    int n = 0;
    int i;

    for (i = 0; i < pstage->nsteps; i++)
        hxci_steps += pstage->steps[i].kind == STEP_HXCI;
    if (hxci_steps && !pnode->st.hxci)
    {
        for (i = 0; i < prun->pl.with.count; i++)
        {
            if (strcmp((const char *)prun->pl.with.items[i], "hxci") == 0)
                build = i;
        }
    }
    pjob->acts = (nact *)hx_calloc((size_t)(2 + prun->pl.with.count +
                                            pstage->nsteps),
                                   sizeof *pjob->acts);
    pact = &pjob->acts[n++];
    pact->kind = ACT_CHECKOUT;
    pact->sib = -1;
    pact->title = hx_printf("check out %s %s",
                            pnode->projects[prun->project].cfg->name,
                            node_short_(prun->rev));
    for (i = 0; i < prun->pl.with.count; i++)
    {
        pact = &pjob->acts[n++];
        pact->kind = ACT_CHECKOUT;
        pact->sib = i;
        pact->title = hx_printf("check out %s %s",
                                (const char *)prun->pl.with.items[i],
                                node_short_(prun->sib_rev[i]));
    }
    if (build >= 0)
    {
        pact = &pjob->acts[n++];
        pact->kind = ACT_BUILD_HXCI;
        pact->sib = build;
        pact->title = hx_strdup("build hxci");
    }
    for (i = 0; i < pstage->nsteps; i++)
    {
        pact = &pjob->acts[n++];
        pact->kind = pstage->steps[i].kind == STEP_HXCI ? ACT_HXCI : ACT_RUN;
        pact->step = i;
        pact->sib = -1;
        pact->title = hx_printf("%s%s",
                                pact->kind == ACT_HXCI ? "hxci " : "",
                                pstage->steps[i].text);
    }
    pjob->nacts = n;
}

static char *node_src_dir_(const nproject *pp, const char *name)
{
    char *psrc = hx_path_join(pp->work, "src");
    char *pdir = hx_path_join(psrc, name);

    free(psrc);
    return pdir;
}

/* The hxci an hxci step runs: built from `with`, the station's, or PATH's. */
static char *node_hxci_path_(const node *pnode, const njob *pjob)
{
    char *ppath = hx_path_join(pjob->dir, "hxci.path");
    char *text = hx_read_file(ppath, NULL);

    free(ppath);
    if (text)
    {
        text[strcspn(text, "\r\n")] = '\0';
        if (*text)
            return text;
        free(text);
    }
    return hx_strdup(pnode->st.hxci ? pnode->st.hxci : "hxci");
}

static char *node_actlog_(const njob *pjob)
{
    return hx_path_join(pjob->dir, "act.log");
}

static int node_start_act_(node *pnode, njob *pjob, char *err,
                           size_t errsize)
{
    const nrun *prun = pjob->run;
    const nproject *pp = &pnode->projects[prun->project];
    const pl_stage *pstage = &prun->pl.stages[pjob->stage];
    const nact *pact = &pjob->acts[pjob->act];
    const nproject *pq;
    const char *pgreen;
    hx_vec env = { 0 };
    hx_buf script = { 0 };
    plat_spawn_opts opts;
    const char *argv[4];
    char *plog;
    char *pkey;
    char *psrc = node_src_dir_(pp, pp->cfg->name);
    int i;

    hx_vec_push(&env, hx_printf("HXCC_JOB=%s", pjob->dir));
    hx_vec_push(&env, hx_printf("HXCC_JOB_ID=%d", pjob->id));
    hx_vec_push(&env, hx_printf("HXCC_RUN=%d", prun->id));
    hx_vec_push(&env, hx_printf("HXCC_PROJECT=%s", pp->cfg->name));
    hx_vec_push(&env, hx_printf("HXCC_STAGE=%s", pstage->name));
    hx_vec_push(&env, hx_printf("HXCC_BRANCH=%s", prun->branch));
    hx_vec_push(&env, hx_printf("HXCC_REV=%s", prun->rev));
    hx_vec_push(&env, hx_printf("HXCC_TRIGGER=%s",
                                node_trigger_name(prun->trigger)));
    hx_vec_push(&env, hx_printf("HXCC_NODE=%s", pnode->st.name));
    hx_vec_push(&env, hx_printf("HXCC_SRC=%s", psrc));
    hx_vec_push(&env, hx_printf("HXCC_CLEAN=%d", pjob->clean));
    for (i = 0; i < pstage->env.count; i++)
        hx_vec_push(&env, hx_strdup((const char *)pstage->env.items[i]));

    switch (pact->kind)
    {
    case ACT_CHECKOUT:
    case ACT_BUILD_HXCI:
        if (pact->sib < 0)
        {
            pq = pp;
            hx_vec_push(&env, hx_printf("HXCC_CO_REV=%s", prun->rev));
        }
        else
        {
            pq = &pnode->projects[node_project_(
                pnode, (const char *)prun->pl.with.items[pact->sib])];
            hx_vec_push(&env,
                        hx_printf("HXCC_CO_REV=%s", prun->sib_rev[pact->sib]));
        }
        {
            char *pdir = node_src_dir_(pp, pq->cfg->name);

            hx_vec_push(&env, hx_printf("HXCC_DIR=%s", pdir));
            free(pdir);
        }
        hx_vec_push(&env, hx_printf("HXCC_URL=%s", pq->mirror));
        hx_vec_push(&env, hx_printf("HXCC_CO_NAME=%s", pq->cfg->name));
        if (pact->kind == ACT_CHECKOUT)
            hx_buf_add(&script, node_checkout_sh_);
        else
        {
            char *pwork = hx_path_parent(pp->work);
            char *pcache = hx_path_join(pwork, ".hxci");

            hx_vec_push(&env, hx_printf("HXCC_HXCI_CACHE=%s", pcache));
            free(pcache);
            free(pwork);
            hx_buf_add(&script, node_build_hxci_sh_);
        }
        break;
    case ACT_RUN:
        hx_buf_add(&script, "cd \"$HXCC_SRC\" || exit 2\n");
        hx_buf_add(&script, pstage->steps[pact->step].text);
        hx_buf_add(&script, "\n");
        break;
    default:
        {
            char *phxci = node_hxci_path_(pnode, pjob);
            char *ptemp = hx_path_join(pp->work, "temp");

            hx_vec_push(&env, hx_printf("HXCC_HXCI=%s", phxci));
            hx_vec_push(&env, hx_printf("HXCC_TEMP=%s", ptemp));
            hx_vec_push(&env, hx_printf("HXCC_N=%d", pact->step + 1));
            hx_vec_push(&env, hx_printf("HXCC_ARGS=%s",
                                        pstage->steps[pact->step].text));
            pkey = hx_printf("%s/%s", pp->cfg->name, pstage->name);
            pgreen = nkv_get_(&pnode->green, pkey);
            free(pkey);
            hx_vec_push(&env, hx_printf("HXCC_SINCE=%s", pgreen ? pgreen : ""));
            free(phxci);
            free(ptemp);
            hx_buf_add(&script, node_hxci_sh_);
            hx_buf_add(&script, pstage->steps[pact->step].text);
            hx_buf_addf(&script, " > \"$HXCC_JOB/summary-%d.json\"\n",
                        pact->step + 1);
        }
        break;
    }
    hx_vec_push(&env, NULL);

    argv[0] = pnode->st.shell;
    argv[1] = "-c";
    argv[2] = script.data;
    argv[3] = NULL;
    plog = node_actlog_(pjob);
    memset(&opts, 0, sizeof opts);
    opts.argv = argv;
    opts.env = (const char *const *)env.items;
    opts.out_path = plog;
    opts.err_path = plog;
    pjob->proc = plat_spawn(&opts, err, errsize);
    pjob->act_started = plat_now_ms();
    free(plog);
    free(psrc);
    hx_buf_free(&script);
    env.count--;    /* the NULL */
    hx_vec_free(&env);
    return pjob->proc ? 0 : -1;
}

/* The action's output, framed, onto the end of job.log. */
static void node_append_log_(const njob *pjob, const char *footer)
{
    char *plog = node_actlog_(pjob);
    char *pjoblog = hx_path_join(pjob->dir, "job.log");
    char *text = hx_read_file(plog, NULL);
    FILE *pfile = plat_fopen(pjoblog, "ab");

    if (pfile)
    {
        fprintf(pfile, "== [%d/%d] %s\n", pjob->act + 1, pjob->nacts,
                pjob->acts[pjob->act].title);
        if (text)
        {
            fputs(text, pfile);
            if (*text && text[strlen(text) - 1] != '\n')
                fputc('\n', pfile);
        }
        fprintf(pfile, "== %s\n", footer);
        fclose(pfile);
    }
    plat_remove(plog);
    free(text);
    free(plog);
    free(pjoblog);
}

/* hxci's summary-N.json: the counts, and which tests failed. */
static void node_read_summary_(njob *pjob, int step)
{
    char name[32];
    char *ppath;
    char *text;
    char err[128];
    hx_json *pdoc;
    const hx_json *ptests;
    const hx_json *pcounts;
    const char *pstatus;
    const char *pid;
    int i;

    snprintf(name, sizeof name, "summary-%d.json", step + 1);
    ppath = hx_path_join(pjob->dir, name);
    text = hx_read_file(ppath, NULL);
    free(ppath);
    pdoc = text ? hx_json_parse(text, err, sizeof err) : NULL;
    free(text);
    if (!pdoc)
        return;
    ptests = hx_json_get(pdoc, "tests");
    pcounts = hx_json_get(pdoc, "counts");
    if (ptests && ptests->kind == HX_JSON_ARRAY)
    {
        pjob->tests += ptests->count;
        for (i = 0; i < ptests->count; i++)
        {
            pstatus = hx_json_str(ptests->items[i], "status");
            pid = hx_json_str(ptests->items[i], "id");
            if (pstatus && pid &&
                (strcmp(pstatus, "fail") == 0 ||
                 strcmp(pstatus, "crash") == 0 ||
                 strcmp(pstatus, "timeout") == 0) &&
                pjob->failures.count < NODE_MAX_FAILURES)
                hx_vec_push(&pjob->failures, hx_strdup(pid));
        }
    }
    if (pcounts)
    {
        pjob->failed += (int)(hx_json_num(pcounts, "fail", 0) +
                              hx_json_num(pcounts, "crash", 0) +
                              hx_json_num(pcounts, "timeout", 0));
        pjob->flaky += (int)hx_json_num(pcounts, "flaky", 0);
    }
    hx_json_free(pdoc);
}

/* Who to blame: only when this stage passed last time on this branch
 * (design §11.2; narrowing with hxci affected comes in milestone 4). */
static void node_suspects_(node *pnode, njob *pjob)
{
    const nrun *prun = pjob->run;
    const nproject *pp = &pnode->projects[prun->project];
    const vcs_commit *pc;
    const char *plast;
    hx_buf buf = { 0 };
    char *pkey;
    int i;

    if (prun->trigger != TRIG_COMMIT || prun->commits.count == 0)
        return;
    pkey = hx_printf("%s/%s/%s", pp->cfg->name,
                     prun->pl.stages[pjob->stage].name, prun->branch);
    plast = nkv_get_(&pnode->last, pkey);
    free(pkey);
    if (plast && strcmp(plast, "passed") != 0)
        return;
    for (i = 0; i < prun->commits.count && i < 5; i++)
    {
        pc = (const vcs_commit *)prun->commits.items[i];
        hx_buf_addf(&buf, "%s%s <%s> (%s)", i ? ", " : "", pc->name,
                    pc->email, node_short_(pc->rev));
    }
    if (prun->commits.count > 5)
        hx_buf_addf(&buf, " and %d more", prun->commits.count - 5);
    pjob->suspects = buf.data;
}

static void node_finish_(node *pnode, njob *pjob, int state, char *why)
{
    const nrun *prun = pjob->run;
    const nproject *pp = &pnode->projects[prun->project];
    char tests[96] = "";

    pjob->state = state;
    free(pjob->why);
    pjob->why = why;
    pjob->ended = plat_wall_ms();
    if (state == JOB_FAILED)
        node_suspects_(pnode, pjob);
    if (pjob->tests)
        snprintf(tests, sizeof tests, ", %d tests, %d failed%s", pjob->tests,
                 pjob->failed, pjob->flaky ? ", some flaky" : "");
    node_say_(pnode, "job %d %s/%s %s%s%s%s (%.1f s)%s%s", pjob->id,
              pp->cfg->name, prun->pl.stages[pjob->stage].name,
              node_state_name(state), why ? ": " : "", why ? why : "", tests,
              pjob->started > 0 ? (pjob->ended - pjob->started) / 1000.0
                                : 0.0,
              pjob->suspects ? "; suspects: " : "",
              pjob->suspects ? pjob->suspects : "");
    node_record_(pnode, pjob);
    if (pjob->dir)
        node_trim_jobs_(pnode);
}

static void node_start_job_(node *pnode, njob *pjob)
{
    const nrun *prun = pjob->run;
    const nproject *pp = &pnode->projects[prun->project];
    char name[16];
    char err[256];

    snprintf(name, sizeof name, "%d", pjob->id);
    pjob->dir = hx_path_join(pnode->jobs_dir, name);
    plat_rmtree(pjob->dir);
    plat_mkdirs(pjob->dir);
    plat_mkdirs(pp->work);
    pjob->clean = pp->work_run != prun->id;
    pnode->projects[prun->project].work_run = prun->id;
    node_build_acts_(pnode, pjob);
    pjob->state = JOB_RUNNING;
    pjob->started = plat_wall_ms();
    pjob->deadline = plat_now_ms() +
                     1000.0 * prun->pl.stages[pjob->stage].timeout_s;
    pjob->act = 0;
    node_say_(pnode, "job %d %s/%s started: %s at %s (%s)", pjob->id,
              pp->cfg->name, prun->pl.stages[pjob->stage].name, prun->branch,
              node_short_(prun->rev), node_trigger_name(prun->trigger));
    if (node_start_act_(pnode, pjob, err, sizeof err) != 0)
        node_finish_(pnode, pjob, JOB_ERROR, hx_strdup(err));
}

/* Checks on a running job's action; starts the next when it is done. */
static void node_advance_(node *pnode, njob *pjob)
{
    const nact *pact;
    plat_exit ex;
    char text[64];
    char footer[128];
    char err[256];
    double secs;
    int timed_out = 0;
    int code;

    if (!pjob->proc)
        return;
    if (!plat_wait(pjob->proc, 0, &ex))
    {
        if (plat_now_ms() < pjob->deadline)
            return;
        plat_kill(pjob->proc);
        plat_wait(pjob->proc, -1, &ex);
        timed_out = 1;
    }
    plat_proc_free(pjob->proc);
    pjob->proc = NULL;
    pact = &pjob->acts[pjob->act];
    secs = (plat_now_ms() - pjob->act_started) / 1000.0;
    plat_exit_text(&ex, text, sizeof text);
    snprintf(footer, sizeof footer, "%s (%.1f s)",
             timed_out ? "timed out" : text, secs);
    node_append_log_(pjob, footer);
    code = ex.signaled ? -1 : (int)ex.code;
    if (pact->kind == ACT_HXCI)
        node_read_summary_(pjob, pact->step);

    if (timed_out)
    {
        node_finish_(pnode, pjob, JOB_FAILED,
                     hx_printf("timed out after %d s in: %s",
                               pjob->run->pl.stages[pjob->stage].timeout_s,
                               pact->title));
        return;
    }
    if (code != 0)
    {
        switch (pact->kind)
        {
        case ACT_CHECKOUT:
        case ACT_BUILD_HXCI:
            node_finish_(pnode, pjob, JOB_ERROR,
                         hx_printf("%s: %s", pact->title, text));
            break;
        case ACT_RUN:
            node_finish_(pnode, pjob, JOB_FAILED,
                         hx_printf("step %d (%s): %s", pact->step + 1,
                                   pact->title, text));
            break;
        default:
            if (code == 1)
                node_finish_(pnode, pjob, JOB_FAILED,
                             pjob->failed
                                 ? hx_printf("hxci: %d test%s failed",
                                             pjob->failed,
                                             pjob->failed == 1 ? "" : "s")
                                 : hx_strdup("hxci: the run did not pass"));
            else if (code == 130)
                node_finish_(pnode, pjob, JOB_CANCELLED,
                             hx_strdup("hxci was interrupted"));
            else
                node_finish_(pnode, pjob, JOB_ERROR,
                             hx_printf("hxci could not run the tests (%s)",
                                       text));
            break;
        }
        return;
    }
    if (++pjob->act == pjob->nacts)
    {
        node_finish_(pnode, pjob, JOB_PASSED, NULL);
        return;
    }
    if (node_start_act_(pnode, pjob, err, sizeof err) != 0)
        node_finish_(pnode, pjob, JOB_ERROR, hx_strdup(err));
}

/* -- scheduling ---------------------------------------------------------- */

static int node_project_busy_(const node *pnode, int project)
{
    const njob *pjob;
    int i;

    for (i = 0; i < pnode->jobs.count; i++)
    {
        pjob = (const njob *)pnode->jobs.items[i];
        if (pjob->state == JOB_RUNNING && pjob->run->project == project)
            return 1;
    }
    return 0;
}

/* 1: its stages before it passed; 0: not yet; -1: one did not pass (it is
 * then skipped). */
static int node_ready_(const njob *pjob, const char **pblocker)
{
    const nrun *prun = pjob->run;
    const pl_stage *pstage = &prun->pl.stages[pjob->stage];
    const njob *pdep;
    int ready = 1;
    int i;

    for (i = 0; i < pstage->after.count; i++)
    {
        pdep = prun->jv[pipeline_stage(&prun->pl,
                                       (const char *)pstage->after.items[i])];
        if (!node_final_(pdep->state))
            ready = 0;
        else if (pdep->state != JOB_PASSED)
        {
            *pblocker = prun->pl.stages[pdep->stage].name;
            return -1;
        }
    }
    return ready;
}

static void node_schedule_(node *pnode)
{
    njob *pjob;
    njob *pbest;
    const char *pblocker;
    hx_buf labels;
    int running = 0;
    int ready;
    int i;
    int k;

    for (i = 0; i < pnode->jobs.count; i++)
    {
        pjob = (njob *)pnode->jobs.items[i];
        running += pjob->state == JOB_RUNNING;
        if (pjob->state != JOB_QUEUED)
            continue;
        pblocker = NULL;
        if (node_ready_(pjob, &pblocker) < 0)
        {
            node_finish_(pnode, pjob, JOB_SKIPPED,
                         hx_printf("after %s, which did not pass", pblocker));
            continue;
        }
        if (!station_has_labels(&pnode->st,
                                &pjob->run->pl.stages[pjob->stage].on))
        {
            memset(&labels, 0, sizeof labels);
            hx_buf_add(&labels, "");
            for (k = 0; k < pjob->run->pl.stages[pjob->stage].on.count; k++)
                hx_buf_addf(&labels, "%s%s", k ? " " : "",
                            (const char *)pjob->run->pl.stages[pjob->stage]
                                .on.items[k]);
            node_finish_(pnode, pjob, JOB_ERROR,
                         hx_printf("no agent here has the labels %s",
                                   labels.data));
            hx_buf_free(&labels);
        }
    }
    while (running < pnode->st.slots)
    {
        pbest = NULL;
        for (i = 0; i < pnode->jobs.count; i++)
        {
            pjob = (njob *)pnode->jobs.items[i];
            if (pjob->state != JOB_QUEUED)
                continue;
            pblocker = NULL;
            ready = node_ready_(pjob, &pblocker);
            if (ready != 1 || node_project_busy_(pnode, pjob->run->project))
                continue;
            if (!pbest || pjob->run->trigger < pbest->run->trigger ||
                (pjob->run->trigger == pbest->run->trigger &&
                 pjob->queued < pbest->queued))
                pbest = pjob;
        }
        if (!pbest)
            break;
        node_start_job_(pnode, pbest);
        running++;
    }
}

/* Finished runs: say so once, and forget the oldest. */
static void node_runs_(node *pnode)
{
    nrun *prun;
    int result;
    int finished = 0;
    int i;
    int k;
    int kept;

    for (i = 0; i < pnode->runs.count; i++)
    {
        prun = (nrun *)pnode->runs.items[i];
        if (!prun->done)
        {
            result = node_run_result(pnode, prun->id);
            if (result >= 0)
            {
                prun->done = 1;
                node_say_(pnode, "run %d %s: %s", prun->id,
                          pnode->projects[prun->project].cfg->name,
                          node_state_name(result));
            }
        }
        finished += prun->done;
    }
    while (finished > NODE_KEEP_RUNS)
    {
        for (i = 0; i < pnode->runs.count; i++)
        {
            if (((nrun *)pnode->runs.items[i])->done)
                break;
        }
        prun = (nrun *)pnode->runs.items[i];
        kept = 0;
        for (k = 0; k < pnode->jobs.count; k++)
        {
            if (((njob *)pnode->jobs.items[k])->run == prun)
                node_free_job_((njob *)pnode->jobs.items[k]);
            else
                pnode->jobs.items[kept++] = pnode->jobs.items[k];
        }
        pnode->jobs.count = kept;
        node_free_run_(prun);
        memmove(&pnode->runs.items[i], &pnode->runs.items[i + 1],
                (size_t)(pnode->runs.count - i - 1) * sizeof(void *));
        pnode->runs.count--;
        finished--;
    }
}

/* Nightly times, in local time, fire once in their minute. */
static void node_nightly_(node *pnode)
{
    time_t now = time(NULL);
    struct tm *ptm = localtime(&now);
    nproject *pp;
    char err[512];
    long key;
    int minute;
    int i;
    int k;

    if (!ptm)
        return;
    minute = ptm->tm_hour * 60 + ptm->tm_min;
    key = ((long)ptm->tm_year * 400 + ptm->tm_yday) * 1440 + minute;
    for (i = 0; i < pnode->nprojects; i++)
    {
        pp = &pnode->projects[i];
        if (!pp->have_pl || pp->nightly_key == key)
            continue;
        for (k = 0; k < pp->pl.nnightly; k++)
        {
            if (pp->pl.nightly[k] != minute)
                continue;
            pp->nightly_key = key;
            if (node_queue_(pnode, i, NULL, TRIG_NIGHTLY, NULL, err,
                            sizeof err) < 0)
                node_say_(pnode, "%s: nightly: %s", pp->cfg->name, err);
            break;
        }
    }
}

void node_tick(node *pnode, int serving)
{
    nproject *pp;
    npend *ppend;
    double now = plat_now_ms();
    char err[512];
    int i;
    int k;

    if (serving)
    {
        for (i = 0; i < pnode->nprojects; i++)
        {
            pp = &pnode->projects[i];
            if (now >= pp->next_poll)
            {
                pp->next_poll = now + 1000.0 * pnode->st.poll_s;
                if (node_poll(pnode, pp->cfg->name, 1, err, sizeof err) != 0)
                    node_say_(pnode, "%s: %s", pp->cfg->name, err);
                now = plat_now_ms();
            }
            for (k = 0; k < pp->pend.count; k++)
            {
                ppend = (npend *)pp->pend.items[k];
                if (now < ppend->due)
                    continue;
                if (node_queue_(pnode, i, ppend->branch, TRIG_COMMIT,
                                ppend->from, err, sizeof err) < 0)
                    node_say_(pnode, "%s: %s", pp->cfg->name, err);
                free(ppend->branch);
                free(ppend);
                memmove(&pp->pend.items[k], &pp->pend.items[k + 1],
                        (size_t)(pp->pend.count - k - 1) * sizeof(void *));
                pp->pend.count--;
                k--;
            }
        }
        node_nightly_(pnode);
    }
    for (i = 0; i < pnode->jobs.count; i++)
        node_advance_(pnode, (njob *)pnode->jobs.items[i]);
    node_schedule_(pnode);
    node_runs_(pnode);
}

int node_run_result(const node *pnode, int run)
{
    static const int rank[] = { 0, 0, 0, 3, 4, 2, 1 };
    const nrun *prun;
    int worst = JOB_PASSED;
    int i;
    int k;

    for (i = 0; i < pnode->runs.count; i++)
    {
        prun = (const nrun *)pnode->runs.items[i];
        if (prun->id != run)
            continue;
        for (k = 0; k < prun->count; k++)
        {
            if (!node_final_(prun->jv[k]->state))
                return -1;
            if (rank[prun->jv[k]->state] > rank[worst])
                worst = prun->jv[k]->state;
        }
        return worst;
    }
    return -1;
}

int node_busy(const node *pnode)
{
    int i;

    for (i = 0; i < pnode->jobs.count; i++)
    {
        if (!node_final_(((const njob *)pnode->jobs.items[i])->state))
            return 1;
    }
    return 0;
}

void node_stop(node *pnode)
{
    njob *pjob;
    plat_exit ex;
    int i;

    for (i = 0; i < pnode->jobs.count; i++)
    {
        pjob = (njob *)pnode->jobs.items[i];
        if (pjob->state == JOB_RUNNING && pjob->proc)
        {
            plat_kill(pjob->proc);
            plat_wait(pjob->proc, -1, &ex);
            plat_proc_free(pjob->proc);
            pjob->proc = NULL;
            node_append_log_(pjob, "killed: hxcc is stopping");
            node_finish_(pnode, pjob, JOB_CANCELLED,
                         hx_strdup("hxcc stopped"));
        }
        else if (pjob->state == JOB_QUEUED)
        {
            pjob->state = JOB_CANCELLED;
            pjob->ended = plat_wall_ms();
        }
    }
}

const station *node_station(const node *pnode)
{
    return &pnode->st;
}

int node_describe(node *pnode, const char *project)
{
    int index = node_project_(pnode, project);
    const nproject *pp;
    const vcs_head *phead;
    const pl_stage *pstage;
    pipeline pl;
    char err[512];
    int i;
    int k;

    if (index < 0)
        return -1;
    pp = &pnode->projects[index];
    phead = pp->branch ? node_head_(pp, pp->branch) : NULL;
    printf("project %s: %s, %s at %s\n", project, pp->cfg->url,
           pp->branch ? pp->branch : "?",
           phead ? node_short_(phead->rev) : "(missing)");
    if (!phead)
        return -1;
    if (!pp->cfg->pipeline_file)
    {
        char *text = vcs_show(pp->mirror, phead->rev, pp->cfg->pipeline,
                              pnode->tmp);

        if (!text)
        {
            printf("  no %s: a sibling of other projects only\n",
                   pp->cfg->pipeline);
            return 0;
        }
        free(text);
    }
    if (node_pipeline_(pnode, pp, phead->rev, &pl, err, sizeof err) != 0)
    {
        printf("  %s\n", err);
        return -1;
    }
    printf("  triggers:");
    for (i = 0; i < pl.commit.count; i++)
        printf(" commit %s", (const char *)pl.commit.items[i]);
    if (pl.commit.count && pl.quiet_s)
        printf(" (quiet %d s)", pl.quiet_s);
    for (i = 0; i < pl.upstream.count; i++)
        printf(" upstream %s", (const char *)pl.upstream.items[i]);
    for (i = 0; i < pl.nnightly; i++)
        printf(" nightly %02d:%02d", pl.nightly[i] / 60, pl.nightly[i] % 60);
    if (!pl.commit.count && !pl.upstream.count && !pl.nnightly)
        printf(" none (hxcc run only)");
    printf("\n");
    if (pl.with.count)
    {
        printf("  with:");
        for (i = 0; i < pl.with.count; i++)
            printf(" %s", (const char *)pl.with.items[i]);
        printf("\n");
    }
    for (i = 0; i < pl.nstages; i++)
    {
        pstage = &pl.stages[i];
        printf("  stage %s: %d step%s", pstage->name, pstage->nsteps,
               pstage->nsteps == 1 ? "" : "s");
        if (pstage->after.count)
        {
            printf(", after");
            for (k = 0; k < pstage->after.count; k++)
                printf(" %s", (const char *)pstage->after.items[k]);
        }
        if (pstage->on.count)
        {
            printf(", on");
            for (k = 0; k < pstage->on.count; k++)
                printf(" %s", (const char *)pstage->on.items[k]);
        }
        if (!station_has_labels(&pnode->st, &pstage->on))
            printf(" (no agent here has those labels)");
        printf("\n");
    }
    pipeline_free(&pl);
    return 0;
}
