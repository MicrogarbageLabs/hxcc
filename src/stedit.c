/* stedit.c - editing a station's projects; see stedit.h. */
#include "stedit.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "conf.h"
#include "plat.h"
#include "station.h"
#include "util.h"

static void stedit_free_projects_(stedit *pse)
{
    int i;

    for (i = 0; i < pse->nprojects; i++)
    {
        free(pse->projects[i].name);
        free(pse->projects[i].repo);
        free(pse->projects[i].branch);
        free(pse->projects[i].pipeline);
    }
    free(pse->projects);
    pse->projects = NULL;
    pse->nprojects = 0;
}

static void stedit_free_files_(stedit *pse)
{
    int i;

    for (i = 0; i < pse->nfiles; i++)
    {
        free(pse->files[i].path);
        free(pse->files[i].label);
        free(pse->files[i].instance);
        free(pse->files[i].text);
        free(pse->files[i].saved);
    }
    free(pse->files);
    pse->files = NULL;
    pse->nfiles = 0;
}

static void stedit_add_file_(stedit *pse, char *path, char *label,
                             char *instance)
{
    se_file *pf;
    char *text = hx_read_file(path, NULL);

    pse->files = (se_file *)hx_realloc(
        pse->files, (size_t)(pse->nfiles + 1) * sizeof *pse->files);
    pf = &pse->files[pse->nfiles++];
    pf->path = path;
    pf->label = label;
    pf->instance = instance;
    pf->exists = text != NULL;
    pf->text = text ? text : hx_strdup("");
    pf->saved = hx_strdup(pf->text);
}

static int stedit_instance_(const char *name, int is_dir, void *puser)
{
    if (is_dir)
        hx_vec_push((hx_vec *)puser, hx_strdup(name));
    return 1;
}

static int stedit_cmp_(const void *pa, const void *pb)
{
    return strcmp(*(char *const *)pa, *(char *const *)pb);
}

/* The project list, from each file's text, and the check. */
static void stedit_refresh_(stedit *pse)
{
    conf cf;
    station st;
    char err[256];
    const char *pv;
    se_project *pp;
    int f;
    int i;
    int checked = 0;

    stedit_free_projects_(pse);
    pse->check[0] = '\0';
    for (f = 0; f < pse->nfiles; f++)
    {
        if (conf_parse(pse->files[f].text, pse->files[f].label, &cf, err,
                       sizeof err) != 0)
        {
            if (!pse->check[0])
                snprintf(pse->check, sizeof pse->check, "%s", err);
            continue;
        }
        for (i = 0; i < cf.nsecs; i++)
        {
            if (strcmp(cf.secs[i].kind, "project") != 0)
                continue;
            pse->projects = (se_project *)hx_realloc(
                pse->projects,
                (size_t)(pse->nprojects + 1) * sizeof *pse->projects);
            pp = &pse->projects[pse->nprojects++];
            pp->name = hx_strdup(cf.secs[i].name);
            pp->file = f;
            pv = conf_get(&cf.secs[i], "repo");
            pp->repo = hx_strdup(pv ? pv : "");
            pv = conf_get(&cf.secs[i], "branch");
            pp->branch = hx_strdup(pv ? pv : "");
            pv = conf_get(&cf.secs[i], "pipeline");
            pp->pipeline = hx_strdup(pv ? pv : "");
        }
        conf_free(&cf);
    }
    if (pse->check[0])
        return;
    /* As hxcc reads it: each instance over the shared file. */
    for (f = 1; f < pse->nfiles; f++)
    {
        checked = 1;
        if (station_load_text(pse->dir, pse->files[f].instance,
                              pse->files[0].exists || *pse->files[0].text
                                  ? pse->files[0].text
                                  : NULL,
                              pse->files[f].text, &st, err, sizeof err) != 0)
        {
            snprintf(pse->check, sizeof pse->check, "%s", err);
            return;
        }
        station_free(&st);
    }
    if (!checked)
    {
        if (station_load_text(pse->dir, NULL, pse->files[0].text, NULL, &st,
                              err, sizeof err) != 0)
        {
            snprintf(pse->check, sizeof pse->check, "%s", err);
            return;
        }
        station_free(&st);
    }
}

int stedit_open(stedit *pse, const char *dir, char *err, size_t errsize)
{
    hx_vec names = { 0 };
    char *pinst;
    char *pdir;
    char *ppath;
    int i;

    memset(pse, 0, sizeof *pse);
    if (!plat_is_dir(dir))
    {
        snprintf(err, errsize, "no folder %s", dir);
        return -1;
    }
    pse->dir = hx_strdup(dir);
    stedit_add_file_(pse, hx_path_join(dir, "hxcc.station"),
                     hx_strdup("hxcc.station"), NULL);
    pinst = hx_path_join(dir, "instances");
    if (plat_is_dir(pinst))
        plat_list_dir(pinst, stedit_instance_, &names);
    if (names.count > 1)
        qsort(names.items, (size_t)names.count, sizeof names.items[0],
              stedit_cmp_);
    for (i = 0; i < names.count; i++)
    {
        pdir = hx_path_join(pinst, (const char *)names.items[i]);
        ppath = hx_path_join(pdir, "hxcc.station");
        free(pdir);
        if (!plat_is_file(ppath))
        {
            free(ppath);
            continue;
        }
        stedit_add_file_(pse, ppath,
                         hx_printf("instances/%s", (char *)names.items[i]),
                         hx_strdup((const char *)names.items[i]));
    }
    hx_vec_free(&names);
    free(pinst);
    if (!pse->files[0].exists && pse->nfiles == 1)
    {
        snprintf(err, errsize,
                 "no station in %s: no hxcc.station, no instances/*/hxcc.station",
                 dir);
        stedit_close(pse);
        return -1;
    }
    stedit_refresh_(pse);
    return 0;
}

void stedit_close(stedit *pse)
{
    stedit_free_projects_(pse);
    stedit_free_files_(pse);
    free(pse->dir);
    memset(pse, 0, sizeof *pse);
}

int stedit_find(const stedit *pse, int file, const char *name)
{
    int i;

    for (i = 0; i < pse->nprojects; i++)
    {
        if (pse->projects[i].file == file &&
            strcmp(pse->projects[i].name, name) == 0)
            return i;
    }
    return -1;
}

/* A project name: one word that a section header can hold. */
static int stedit_name_ok_(const char *name, char *err, size_t errsize)
{
    const char *p;

    if (!*name)
    {
        snprintf(err, errsize, "a project needs a name");
        return 0;
    }
    if (strlen(name) > 64)
    {
        snprintf(err, errsize, "a project's name is 64 characters at most");
        return 0;
    }
    for (p = name; *p; p++)
    {
        if (*p == ' ' || *p == '\t' || *p == '[' || *p == ']' || *p == '#' ||
            *p == '=' || *p == '/' || *p == '\\' || (unsigned char)*p < 32)
        {
            snprintf(err, errsize,
                     "a project's name is one word, without [ ] # = / or \\");
            return 0;
        }
    }
    return 1;
}

static int stedit_file_ok_(const stedit *pse, int file, char *err,
                           size_t errsize)
{
    if (file < 0 || file >= pse->nfiles)
    {
        snprintf(err, errsize, "no such file");
        return 0;
    }
    return 1;
}

static void stedit_replace_text_(stedit *pse, int file, char *text)
{
    free(pse->files[file].text);
    pse->files[file].text = text;
    stedit_refresh_(pse);
}

int stedit_set(stedit *pse, int file, const char *project, const char *key,
               const char *value, char *err, size_t errsize)
{
    if (!stedit_file_ok_(pse, file, err, errsize))
        return -1;
    if (stedit_find(pse, file, project) < 0)
    {
        snprintf(err, errsize, "no project %s in %s", project,
                 pse->files[file].label);
        return -1;
    }
    if (strchr(value, '\n') || strchr(value, '\r'))
    {
        snprintf(err, errsize, "a value is one line");
        return -1;
    }
    if (strcmp(key, "name") == 0)
    {
        if (strcmp(value, project) == 0)
            return 0;
        if (!stedit_name_ok_(value, err, errsize))
            return -1;
        if (stedit_find(pse, file, value) >= 0)
        {
            snprintf(err, errsize, "%s already has a project %s",
                     pse->files[file].label, value);
            return -1;
        }
        stedit_replace_text_(pse, file,
                             conf_text_rename(pse->files[file].text, "project",
                                              project, value));
        return 0;
    }
    if (strcmp(key, "repo") != 0 && strcmp(key, "branch") != 0 &&
        strcmp(key, "pipeline") != 0)
    {
        snprintf(err, errsize, "a project has no key %s here", key);
        return -1;
    }
    {
        /* Trimmed, as the parser reads it; a value can't start a comment. */
        char *pv = hx_strdup(value);
        char *ps = pv;
        size_t n;

        while (*ps == ' ' || *ps == '\t')
            ps++;
        n = strlen(ps);
        while (n && (ps[n - 1] == ' ' || ps[n - 1] == '\t'))
            ps[--n] = '\0';
        if (*ps == '#' || strstr(ps, " #") || strstr(ps, "\t#"))
        {
            free(pv);
            snprintf(err, errsize, "a value can't hold \" #\": it would start a comment");
            return -1;
        }
        stedit_replace_text_(pse, file,
                             conf_text_set(pse->files[file].text, "project",
                                           project, key, ps));
        free(pv);
    }
    return 0;
}

int stedit_add(stedit *pse, int file, const char *name, const char *repo,
               char *err, size_t errsize)
{
    char *text;

    if (!stedit_file_ok_(pse, file, err, errsize) ||
        !stedit_name_ok_(name, err, errsize))
        return -1;
    if (stedit_find(pse, file, name) >= 0)
    {
        snprintf(err, errsize, "%s already has a project %s",
                 pse->files[file].label, name);
        return -1;
    }
    if (strchr(repo, '\n') || strchr(repo, '\r'))
    {
        snprintf(err, errsize, "a value is one line");
        return -1;
    }
    /* A key is needed for the section to be written; "git" alone is
     * flagged by the check until the address is filled in. */
    text = conf_text_set(pse->files[file].text, "project", name, "repo",
                         *repo ? repo : "git");
    stedit_replace_text_(pse, file, text);
    return 0;
}

int stedit_remove(stedit *pse, int file, const char *project, char *err,
                  size_t errsize)
{
    if (!stedit_file_ok_(pse, file, err, errsize))
        return -1;
    if (stedit_find(pse, file, project) < 0)
    {
        snprintf(err, errsize, "no project %s in %s", project,
                 pse->files[file].label);
        return -1;
    }
    stedit_replace_text_(pse, file,
                         conf_text_drop(pse->files[file].text, "project",
                                        project));
    return 0;
}

int stedit_dirty(const stedit *pse, int file)
{
    int i;

    for (i = 0; i < pse->nfiles; i++)
    {
        if ((file < 0 || file == i) &&
            strcmp(pse->files[i].text, pse->files[i].saved) != 0)
            return 1;
    }
    return 0;
}

int stedit_save(stedit *pse, char *err, size_t errsize)
{
    char *pdisk;
    char *ptmp;
    int changed;
    int i;

    if (pse->check[0])
    {
        snprintf(err, errsize, "not saved: %s", pse->check);
        return -1;
    }
    /* Nothing is written if a file was changed by someone else. */
    for (i = 0; i < pse->nfiles; i++)
    {
        if (strcmp(pse->files[i].text, pse->files[i].saved) == 0)
            continue;
        pdisk = hx_read_file(pse->files[i].path, NULL);
        changed = pdisk ? !pse->files[i].exists ||
                              strcmp(pdisk, pse->files[i].saved) != 0
                        : pse->files[i].exists;
        free(pdisk);
        if (changed)
        {
            snprintf(err, errsize,
                     "not saved: %s changed on disk since it was read "
                     "(Revert reads it again)",
                     pse->files[i].label);
            return -1;
        }
    }
    for (i = 0; i < pse->nfiles; i++)
    {
        if (strcmp(pse->files[i].text, pse->files[i].saved) == 0)
            continue;
        ptmp = hx_printf("%s.tmp", pse->files[i].path);
        if (hx_write_file(ptmp, pse->files[i].text) != 0 ||
            plat_replace(ptmp, pse->files[i].path) != 0)
        {
            plat_remove(ptmp);
            free(ptmp);
            snprintf(err, errsize, "cannot write %s", pse->files[i].path);
            return -1;
        }
        free(ptmp);
        free(pse->files[i].saved);
        pse->files[i].saved = hx_strdup(pse->files[i].text);
        pse->files[i].exists = 1;
    }
    return 0;
}

int stedit_reload(stedit *pse, char *err, size_t errsize)
{
    stedit fresh;
    char *pdir = hx_strdup(pse->dir);
    int rc = stedit_open(&fresh, pdir, err, errsize);

    free(pdir);
    if (rc != 0)
        return -1;
    stedit_close(pse);
    *pse = fresh;
    return 0;
}
