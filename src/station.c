/* station.c - hxcc.station and .hxcc; see station.h. */
#include "station.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "conf.h"
#include "plat.h"

int conf_duration(const char *text)
{
    long value = 0;
    const char *p = text;

    if (!p || *p < '0' || *p > '9')
        return -1;
    while (*p >= '0' && *p <= '9')
    {
        value = value * 10 + (*p++ - '0');
        if (value > 100000000L)
            return -1;
    }
    if (*p == 'h')
        value *= 3600, p++;
    else if (*p == 'm')
        value *= 60, p++;
    else if (*p == 's')
        p++;
    return *p ? -1 : (int)value;
}

/* -- station ------------------------------------------------------------- */

/* The instance's value if it has one, else the shared file's. */
static const char *station_key_(const conf *pinst, const conf *pshared,
                                const char *key)
{
    const char *pvalue = NULL;

    if (pinst)
        pvalue = conf_get(conf_find(pinst, "station", NULL), key);
    if (!pvalue && pshared)
        pvalue = conf_get(conf_find(pshared, "station", NULL), key);
    return pvalue;
}

static int station_add_project_(station *pst, const conf_sec *psec,
                                const char *confdir, char *err,
                                size_t errsize)
{
    st_project proj;
    const char *prepo = conf_get(psec, "repo");
    const char *pbranch = conf_get(psec, "branch");
    const char *ppipe = conf_get(psec, "pipeline");
    hx_vec words = { 0 };
    int i;

    memset(&proj, 0, sizeof proj);
    if (!*psec->name)
    {
        snprintf(err, errsize, "line %d: [project] needs a name",
                 psec->line);
        return -1;
    }
    if (prepo)
        conf_words(prepo, &words);
    if (words.count != 2)
    {
        hx_vec_free(&words);
        snprintf(err, errsize,
                 "[project %s]: repo = <vcs> <url>, as in repo = git "
                 "https://example.com/x.git",
                 psec->name);
        return -1;
    }
    if (strcmp((char *)words.items[0], "git") != 0)
    {
        snprintf(err, errsize, "[project %s]: %s is not supported yet (git is)",
                 psec->name, (char *)words.items[0]);
        hx_vec_free(&words);
        return -1;
    }
    proj.name = hx_strdup(psec->name);
    proj.vcs = hx_strdup((char *)words.items[0]);
    proj.url = hx_strdup((char *)words.items[1]);
    hx_vec_free(&words);
    proj.branch = pbranch && *pbranch ? hx_strdup(pbranch) : NULL;
    if (ppipe && hx_starts_with(ppipe, "file:"))
    {
        proj.pipeline = hx_path_abs(confdir, ppipe + 5);
        proj.pipeline_file = 1;
    }
    else
        proj.pipeline = hx_strdup(ppipe && *ppipe ? ppipe : ".hxcc");

    for (i = 0; i < pst->nprojects; i++)
    {
        if (strcmp(pst->projects[i].name, proj.name) == 0)
        {
            free(pst->projects[i].name);
            free(pst->projects[i].vcs);
            free(pst->projects[i].url);
            free(pst->projects[i].branch);
            free(pst->projects[i].pipeline);
            pst->projects[i] = proj;
            return 0;
        }
    }
    pst->projects = (st_project *)hx_realloc(
        pst->projects, (size_t)(pst->nprojects + 1) * sizeof *pst->projects);
    pst->projects[pst->nprojects++] = proj;
    return 0;
}

static int station_projects_(station *pst, const conf *pconf,
                             const char *confdir, char *err, size_t errsize)
{
    int i;

    for (i = 0; i < pconf->nsecs; i++)
    {
        if (strcmp(pconf->secs[i].kind, "project") == 0 &&
            station_add_project_(pst, &pconf->secs[i], confdir, err,
                                 errsize) != 0)
            return -1;
    }
    return 0;
}

int station_load(const char *dir, const char *instance, station *pst,
                 char *err, size_t errsize)
{
    char *pshared_path = hx_path_join(dir, "hxcc.station");
    char *pinst_dir = NULL;
    char *pinst_path = NULL;
    char *pshared_text = NULL;
    char *pinst_text = NULL;
    int rc = -1;

    memset(pst, 0, sizeof *pst);
    if (instance)
    {
        pinst_dir = hx_path_join(dir, "instances");
        pinst_path = hx_path_join(pinst_dir, instance);
        free(pinst_dir);
        pinst_dir = pinst_path;
        pinst_path = hx_path_join(pinst_dir, "hxcc.station");
        free(pinst_dir);
        if (!plat_is_file(pinst_path))
        {
            snprintf(err, errsize, "no instance %s: %s is missing", instance,
                     pinst_path);
            goto done;
        }
        pinst_text = hx_read_file(pinst_path, NULL);
        if (!pinst_text)
        {
            snprintf(err, errsize, "cannot read %s", pinst_path);
            goto done;
        }
    }
    if (plat_is_file(pshared_path))
    {
        pshared_text = hx_read_file(pshared_path, NULL);
        if (!pshared_text)
        {
            snprintf(err, errsize, "cannot read %s", pshared_path);
            goto done;
        }
    }
    else if (!pinst_text)
    {
        snprintf(err, errsize, "no station: %s is missing", pshared_path);
        goto done;
    }
    rc = station_load_text(dir, instance, pshared_text, pinst_text, pst, err,
                           errsize);
done:
    free(pshared_text);
    free(pinst_text);
    free(pshared_path);
    free(pinst_path);
    return rc;
}

int station_load_text(const char *dir, const char *instance,
                      const char *shared_text, const char *inst_text,
                      station *pst, char *err, size_t errsize)
{
    conf shared;
    conf inst;
    int have_shared = 0;
    int have_inst = 0;
    char *pshared_path = hx_path_join(dir, "hxcc.station");
    char *pinst_dir = NULL;
    char *pinst_path = NULL;
    const char *pvalue;
    char sub[256];
    int rc = -1;

    memset(pst, 0, sizeof *pst);
    memset(&shared, 0, sizeof shared);
    memset(&inst, 0, sizeof inst);
    if (instance)
    {
        pinst_dir = hx_path_join(dir, "instances");
        pst->dir = hx_path_join(pinst_dir, instance);
        free(pinst_dir);
        pinst_path = hx_path_join(pst->dir, "hxcc.station");
    }
    else
        pst->dir = hx_strdup(dir);

    if (shared_text)
    {
        if (conf_parse(shared_text, pshared_path, &shared, err, errsize) != 0)
            goto done;
        have_shared = 1;
    }
    if (instance && inst_text)
    {
        if (conf_parse(inst_text, pinst_path, &inst, err, errsize) != 0)
            goto done;
        have_inst = 1;
    }
    if (!have_shared && !have_inst)
    {
        snprintf(err, errsize, "no station: %s is missing", pshared_path);
        goto done;
    }

    pvalue = station_key_(have_inst ? &inst : NULL,
                          have_shared ? &shared : NULL, "name");
    pst->name = hx_strdup(pvalue ? pvalue : instance ? instance : "root");
    pvalue = station_key_(have_inst ? &inst : NULL,
                          have_shared ? &shared : NULL, "slots");
    pst->slots = pvalue ? atoi(pvalue) : 1;
    if (pst->slots < 1 || pst->slots > 256)
    {
        snprintf(err, errsize, "[station] slots = %s: 1 to 256", pvalue);
        goto done;
    }
    pvalue = station_key_(have_inst ? &inst : NULL,
                          have_shared ? &shared : NULL, "labels");
    conf_words(pvalue, &pst->labels);
    pvalue = station_key_(have_inst ? &inst : NULL,
                          have_shared ? &shared : NULL, "shell");
    pst->shell = hx_strdup(pvalue && *pvalue ? pvalue : "sh");
    pvalue = station_key_(have_inst ? &inst : NULL,
                          have_shared ? &shared : NULL, "hxci");
    pst->hxci = pvalue && *pvalue ? hx_path_abs(dir, pvalue) : NULL;
    pvalue = station_key_(have_inst ? &inst : NULL,
                          have_shared ? &shared : NULL, "poll");
    pst->poll_s = pvalue ? conf_duration(pvalue) : 60;
    if (pst->poll_s < 1)
    {
        snprintf(err, errsize, "[station] poll = %s: a duration (60s, 5m)",
                 pvalue);
        goto done;
    }
    pvalue = station_key_(have_inst ? &inst : NULL,
                          have_shared ? &shared : NULL, "keep");
    pst->keep = pvalue ? atoi(pvalue) : 200;
    if (pst->keep < 1)
        pst->keep = 1;

    if (have_shared &&
        station_projects_(pst, &shared, dir, sub, sizeof sub) != 0)
    {
        snprintf(err, errsize, "%s: %s", pshared_path, sub);
        goto done;
    }
    if (have_inst &&
        station_projects_(pst, &inst, pst->dir, sub, sizeof sub) != 0)
    {
        snprintf(err, errsize, "%s: %s", pinst_path, sub);
        goto done;
    }
    rc = 0;
done:
    if (have_shared)
        conf_free(&shared);
    if (have_inst)
        conf_free(&inst);
    free(pshared_path);
    free(pinst_path);
    if (rc != 0)
        station_free(pst);
    return rc;
}

void station_free(station *pst)
{
    int i;

    for (i = 0; i < pst->nprojects; i++)
    {
        free(pst->projects[i].name);
        free(pst->projects[i].vcs);
        free(pst->projects[i].url);
        free(pst->projects[i].branch);
        free(pst->projects[i].pipeline);
    }
    free(pst->projects);
    hx_vec_free(&pst->labels);
    free(pst->dir);
    free(pst->name);
    free(pst->shell);
    free(pst->hxci);
    memset(pst, 0, sizeof *pst);
}

const st_project *station_project(const station *pst, const char *name)
{
    int i;

    for (i = 0; i < pst->nprojects; i++)
    {
        if (strcmp(pst->projects[i].name, name) == 0)
            return &pst->projects[i];
    }
    return NULL;
}

int station_has_labels(const station *pst, const hx_vec *pwanted)
{
    int i;
    int k;

    for (i = 0; i < pwanted->count; i++)
    {
        for (k = 0; k < pst->labels.count; k++)
        {
            if (strcmp((char *)pwanted->items[i],
                       (char *)pst->labels.items[k]) == 0)
                break;
        }
        if (k == pst->labels.count)
            return 0;
    }
    return 1;
}

/* -- pipeline ------------------------------------------------------------ */

int pipeline_stage(const pipeline *ppl, const char *name)
{
    int i;

    for (i = 0; i < ppl->nstages; i++)
    {
        if (strcmp(ppl->stages[i].name, name) == 0)
            return i;
    }
    return -1;
}

/* "02:00" -> 120; -1 if not HH:MM. */
static int pipeline_time_(const char *text)
{
    int h;
    int m;
    char tail;

    if (sscanf(text, "%2d:%2d%c", &h, &m, &tail) != 2 || h < 0 || h > 23 ||
        m < 0 || m > 59 || strlen(text) != 5)
        return -1;
    return h * 60 + m;
}

static int pipeline_add_stage_(pipeline *ppl, const conf_sec *psec,
                               const char *path, char *err, size_t errsize)
{
    pl_stage *pstage;
    const conf_kv *pkv;
    int k;

    if (!*psec->name)
    {
        snprintf(err, errsize, "%s:%d: [stage] needs a name", path,
                 psec->line);
        return -1;
    }
    if (pipeline_stage(ppl, psec->name) >= 0)
    {
        snprintf(err, errsize, "%s:%d: a second [stage %s]", path,
                 psec->line, psec->name);
        return -1;
    }
    ppl->stages = (pl_stage *)hx_realloc(
        ppl->stages, (size_t)(ppl->nstages + 1) * sizeof *ppl->stages);
    pstage = &ppl->stages[ppl->nstages++];
    memset(pstage, 0, sizeof *pstage);
    pstage->name = hx_strdup(psec->name);
    pstage->timeout_s = 3600;
    for (k = 0; k < psec->nkv; k++)
    {
        pkv = &psec->kv[k];
        if (strcmp(pkv->key, "run") == 0 || strcmp(pkv->key, "hxci") == 0)
        {
            if (!*pkv->value)
            {
                snprintf(err, errsize, "%s:%d: %s = is empty", path,
                         pkv->line, pkv->key);
                return -1;
            }
            pstage->steps = (pl_step *)hx_realloc(
                pstage->steps,
                (size_t)(pstage->nsteps + 1) * sizeof *pstage->steps);
            pstage->steps[pstage->nsteps].kind =
                pkv->key[0] == 'r' ? STEP_RUN : STEP_HXCI;
            pstage->steps[pstage->nsteps].text = hx_strdup(pkv->value);
            pstage->nsteps++;
        }
        else if (strcmp(pkv->key, "on") == 0)
            conf_words(pkv->value, &pstage->on);
        else if (strcmp(pkv->key, "after") == 0)
            conf_words(pkv->value, &pstage->after);
        else if (strcmp(pkv->key, "env") == 0)
        {
            if (!strchr(pkv->value, '=') || pkv->value[0] == '=')
            {
                snprintf(err, errsize, "%s:%d: env = NAME=value", path,
                         pkv->line);
                return -1;
            }
            hx_vec_push(&pstage->env, hx_strdup(pkv->value));
        }
        else if (strcmp(pkv->key, "timeout") == 0)
        {
            pstage->timeout_s = conf_duration(pkv->value);
            if (pstage->timeout_s < 1)
            {
                snprintf(err, errsize, "%s:%d: timeout = a duration (60m)",
                         path, pkv->line);
                return -1;
            }
        }
        else if (strcmp(pkv->key, "keep") == 0 ||
                 strcmp(pkv->key, "take") == 0)
        {
            /* Artifacts move between agents (milestone 2). On one node the
             * stages of a project share its checkout, so `take` is met. */
        }
        else
        {
            snprintf(err, errsize, "%s:%d: [stage %s] has no key %s", path,
                     pkv->line, psec->name, pkv->key);
            return -1;
        }
    }
    if (pstage->nsteps == 0)
    {
        snprintf(err, errsize, "%s:%d: [stage %s] has no run = or hxci = step",
                 path, psec->line, psec->name);
        return -1;
    }
    return 0;
}

/* Every after = names a stage, and they make no cycle. */
static int pipeline_check_order_(const pipeline *ppl, const char *path,
                                 char *err, size_t errsize)
{
    int *pdone = (int *)hx_calloc((size_t)ppl->nstages + 1, sizeof(int));
    int progress = 1;
    int left = ppl->nstages;
    int i;
    int k;
    int dep;
    int ready;

    for (i = 0; i < ppl->nstages; i++)
    {
        for (k = 0; k < ppl->stages[i].after.count; k++)
        {
            if (pipeline_stage(ppl, (char *)ppl->stages[i].after.items[k]) <
                0)
            {
                snprintf(err, errsize, "%s: [stage %s] after = %s: no such stage",
                         path, ppl->stages[i].name,
                         (char *)ppl->stages[i].after.items[k]);
                free(pdone);
                return -1;
            }
        }
    }
    while (left > 0 && progress)
    {
        progress = 0;
        for (i = 0; i < ppl->nstages; i++)
        {
            if (pdone[i])
                continue;
            ready = 1;
            for (k = 0; k < ppl->stages[i].after.count; k++)
            {
                dep = pipeline_stage(ppl,
                                     (char *)ppl->stages[i].after.items[k]);
                if (!pdone[dep])
                    ready = 0;
            }
            if (ready)
            {
                pdone[i] = 1;
                left--;
                progress = 1;
            }
        }
    }
    free(pdone);
    if (left > 0)
    {
        snprintf(err, errsize, "%s: the stages' after = lines make a cycle",
                 path);
        return -1;
    }
    return 0;
}

int pipeline_parse(const char *text, const char *path, pipeline *ppl,
                   char *err, size_t errsize)
{
    conf cf;
    const conf_sec *psec;
    const conf_kv *pkv;
    hx_vec words = { 0 };
    int i;
    int k;
    int w;
    int minutes;

    memset(ppl, 0, sizeof *ppl);
    if (conf_parse(text, path, &cf, err, errsize) != 0)
        return -1;
    psec = &cf.secs[0];
    for (k = 0; k < psec->nkv; k++)
    {
        pkv = &psec->kv[k];
        if (strcmp(pkv->key, "name") == 0)
        {
            free(ppl->name);
            ppl->name = hx_strdup(pkv->value);
        }
        else if (strcmp(pkv->key, "with") == 0)
            conf_words(pkv->value, &ppl->with);
        else
        {
            snprintf(err, errsize, "%s:%d: no key %s (before any section: "
                                   "name, with)",
                     path, pkv->line, pkv->key);
            goto fail;
        }
    }
    for (i = 1; i < cf.nsecs; i++)
    {
        psec = &cf.secs[i];
        if (strcmp(psec->kind, "stage") == 0)
        {
            if (pipeline_add_stage_(ppl, psec, path, err, errsize) != 0)
                goto fail;
            continue;
        }
        if (strcmp(psec->kind, "trigger") != 0)
        {
            snprintf(err, errsize, "%s:%d: no section [%s] (trigger, stage)",
                     path, psec->line, psec->kind);
            goto fail;
        }
        for (k = 0; k < psec->nkv; k++)
        {
            pkv = &psec->kv[k];
            if (strcmp(pkv->key, "commit") == 0)
                conf_words(pkv->value, &ppl->commit);
            else if (strcmp(pkv->key, "upstream") == 0)
                conf_words(pkv->value, &ppl->upstream);
            else if (strcmp(pkv->key, "quiet") == 0)
            {
                ppl->quiet_s = conf_duration(pkv->value);
                if (ppl->quiet_s < 0)
                {
                    snprintf(err, errsize, "%s:%d: quiet = a duration (3m)",
                             path, pkv->line);
                    goto fail;
                }
            }
            else if (strcmp(pkv->key, "nightly") == 0)
            {
                conf_words(pkv->value, &words);
                for (w = 0; w < words.count; w++)
                {
                    minutes = pipeline_time_((char *)words.items[w]);
                    if (minutes < 0 || ppl->nnightly == PL_MAX_TIMES)
                    {
                        snprintf(err, errsize,
                                 "%s:%d: nightly = HH:MM (up to %d times)",
                                 path, pkv->line, PL_MAX_TIMES);
                        hx_vec_free(&words);
                        goto fail;
                    }
                    ppl->nightly[ppl->nnightly++] = minutes;
                }
                hx_vec_free(&words);
            }
            else if (strcmp(pkv->key, "after") == 0 ||
                     strcmp(pkv->key, "at") == 0)
            {
                snprintf(err, errsize, "%s:%d: %s = is not built yet", path,
                         pkv->line, pkv->key);
                goto fail;
            }
            else
            {
                snprintf(err, errsize, "%s:%d: [trigger] has no key %s", path,
                         pkv->line, pkv->key);
                goto fail;
            }
        }
    }
    if (ppl->nstages == 0)
    {
        snprintf(err, errsize, "%s: no [stage]", path);
        goto fail;
    }
    if (pipeline_check_order_(ppl, path, err, errsize) != 0)
        goto fail;
    conf_free(&cf);
    return 0;
fail:
    conf_free(&cf);
    pipeline_free(ppl);
    return -1;
}

void pipeline_free(pipeline *ppl)
{
    int i;
    int k;

    for (i = 0; i < ppl->nstages; i++)
    {
        for (k = 0; k < ppl->stages[i].nsteps; k++)
            free(ppl->stages[i].steps[k].text);
        free(ppl->stages[i].steps);
        free(ppl->stages[i].name);
        hx_vec_free(&ppl->stages[i].on);
        hx_vec_free(&ppl->stages[i].after);
        hx_vec_free(&ppl->stages[i].env);
    }
    free(ppl->stages);
    free(ppl->name);
    hx_vec_free(&ppl->with);
    hx_vec_free(&ppl->commit);
    hx_vec_free(&ppl->upstream);
    memset(ppl, 0, sizeof *ppl);
}
