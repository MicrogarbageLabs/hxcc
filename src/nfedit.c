/* nfedit.c - editing node files; see nfedit.h. */
#include "nfedit.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "conf.h"
#include "plat.h"
#include "nodeconf.h"
#include "util.h"

static const char *const nfedit_keys_[NF_NKEYS] = {
    "name", "slots", "labels", "shell", "poll", "hxci", "keep"
};

static void nfedit_free_settings_(nf_file *pf)
{
    int k;

    for (k = 0; k < NF_NKEYS; k++)
    {
        free(pf->node[k]);
        pf->node[k] = NULL;
    }
}

static void nfedit_free_projects_(nfedit *pse)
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

static void nfedit_free_files_(nfedit *pse)
{
    int i;

    for (i = 0; i < pse->nfiles; i++)
    {
        free(pse->files[i].path);
        free(pse->files[i].label);
        free(pse->files[i].nodename);
        free(pse->files[i].text);
        free(pse->files[i].saved);
        nfedit_free_settings_(&pse->files[i]);
    }
    free(pse->files);
    pse->files = NULL;
    pse->nfiles = 0;
}

static void nfedit_add_file_(nfedit *pse, char *path, char *label,
                             char *nodename)
{
    nf_file *pf;
    char *text = hx_read_file(path, NULL);

    pse->files = (nf_file *)hx_realloc(
        pse->files, (size_t)(pse->nfiles + 1) * sizeof *pse->files);
    pf = &pse->files[pse->nfiles++];
    memset(pf, 0, sizeof *pf);
    pf->path = path;
    pf->label = label;
    pf->nodename = nodename;
    pf->exists = text != NULL;
    pf->text = text ? text : hx_strdup("");
    pf->saved = hx_strdup(pf->text);
}

static int nfedit_node_fn_(const char *name, int is_dir, void *puser)
{
    if (is_dir)
        hx_vec_push((hx_vec *)puser, hx_strdup(name));
    return 1;
}

static int nfedit_cmp_(const void *pa, const void *pb)
{
    return strcmp(*(char *const *)pa, *(char *const *)pb);
}

/* The settings and projects, from each file's text, and the check. */
static void nfedit_refresh_(nfedit *pse)
{
    conf cf;
    nodeconf st;
    char err[256];
    const char *pv;
    nf_project *pp;
    int f;
    int i;
    int checked = 0;

    nfedit_free_projects_(pse);
    pse->check[0] = '\0';
    for (f = 0; f < pse->nfiles; f++)
    {
        nfedit_free_settings_(&pse->files[f]);
        if (conf_parse(pse->files[f].text, pse->files[f].label, &cf, err,
                       sizeof err) != 0)
        {
            if (!pse->check[0])
                snprintf(pse->check, sizeof pse->check, "%s", err);
            continue;
        }
        for (i = 0; i < NF_NKEYS; i++)
        {
            pv = conf_get(conf_find(&cf, "node", NULL), nfedit_keys_[i]);
            pse->files[f].node[i] = pv ? hx_strdup(pv) : NULL;
        }
        for (i = 0; i < cf.nsecs; i++)
        {
            if (strcmp(cf.secs[i].kind, "project") != 0)
                continue;
            pse->projects = (nf_project *)hx_realloc(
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
    /* As hxcc reads it: each node over the shared file. */
    for (f = 1; f < pse->nfiles; f++)
    {
        checked = 1;
        if (nodeconf_load_text(pse->dir, pse->files[f].nodename,
                              pse->files[0].exists || *pse->files[0].text
                                  ? pse->files[0].text
                                  : NULL,
                              pse->files[f].text, &st, err, sizeof err) != 0)
        {
            /* A setting's message doesn't say whose; a project's does. */
            if (hx_starts_with(err, "[node]"))
                snprintf(pse->check, sizeof pse->check, "%.60s: %.180s",
                         pse->files[f].nodename, err);
            else
                snprintf(pse->check, sizeof pse->check, "%s", err);
            return;
        }
        nodeconf_free(&st);
    }
    if (!checked)
    {
        if (nodeconf_load_text(pse->dir, NULL, pse->files[0].text, NULL, &st,
                              err, sizeof err) != 0)
        {
            snprintf(pse->check, sizeof pse->check, "%s", err);
            return;
        }
        nodeconf_free(&st);
    }
}

int nfedit_open(nfedit *pse, const char *dir, char *err, size_t errsize)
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
    nfedit_add_file_(pse, hx_path_join(dir, "hxcc.node"),
                     hx_strdup("hxcc.node"), NULL);
    pinst = hx_path_join(dir, "nodes");
    if (plat_is_dir(pinst))
        plat_list_dir(pinst, nfedit_node_fn_, &names);
    if (names.count > 1)
        qsort(names.items, (size_t)names.count, sizeof names.items[0],
              nfedit_cmp_);
    for (i = 0; i < names.count; i++)
    {
        pdir = hx_path_join(pinst, (const char *)names.items[i]);
        ppath = hx_path_join(pdir, "hxcc.node");
        free(pdir);
        if (!plat_is_file(ppath))
        {
            free(ppath);
            continue;
        }
        nfedit_add_file_(pse, ppath,
                         hx_printf("nodes/%s", (char *)names.items[i]),
                         hx_strdup((const char *)names.items[i]));
    }
    hx_vec_free(&names);
    free(pinst);
    if (!pse->files[0].exists && pse->nfiles == 1)
    {
        snprintf(err, errsize,
                 "no node files in %s: no hxcc.node, no nodes/*/hxcc.node",
                 dir);
        nfedit_close(pse);
        return -1;
    }
    nfedit_refresh_(pse);
    return 0;
}

void nfedit_close(nfedit *pse)
{
    nfedit_free_projects_(pse);
    nfedit_free_files_(pse);
    free(pse->dir);
    memset(pse, 0, sizeof *pse);
}

int nfedit_find(const nfedit *pse, int file, const char *name)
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
static int nfedit_name_ok_(const char *name, char *err, size_t errsize)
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

static int nfedit_file_ok_(const nfedit *pse, int file, char *err,
                           size_t errsize)
{
    if (file < 0 || file >= pse->nfiles)
    {
        snprintf(err, errsize, "no such file");
        return 0;
    }
    return 1;
}

static void nfedit_replace_text_(nfedit *pse, int file, char *text)
{
    free(pse->files[file].text);
    pse->files[file].text = text;
    nfedit_refresh_(pse);
}

/* key = value in a section, trimmed as the parser reads it. */
static int nfedit_put_(nfedit *pse, int file, const char *kind,
                       const char *name, const char *key, const char *value,
                       char *err, size_t errsize)
{
    char *pv;
    char *ps;
    size_t n;

    if (strchr(value, '\n') || strchr(value, '\r'))
    {
        snprintf(err, errsize, "a value is one line");
        return -1;
    }
    pv = hx_strdup(value);
    ps = pv;
    while (*ps == ' ' || *ps == '\t')
        ps++;
    n = strlen(ps);
    while (n && (ps[n - 1] == ' ' || ps[n - 1] == '\t'))
        ps[--n] = '\0';
    if (*ps == '#' || strstr(ps, " #") || strstr(ps, "\t#"))
    {
        free(pv);
        snprintf(err, errsize,
                 "a value can't hold \" #\": it would start a comment");
        return -1;
    }
    nfedit_replace_text_(pse, file, conf_text_set(pse->files[file].text, kind,
                                                  name, key, ps));
    free(pv);
    return 0;
}

int nfedit_set(nfedit *pse, int file, const char *project, const char *key,
               const char *value, char *err, size_t errsize)
{
    if (!nfedit_file_ok_(pse, file, err, errsize))
        return -1;
    if (nfedit_find(pse, file, project) < 0)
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
        if (!nfedit_name_ok_(value, err, errsize))
            return -1;
        if (nfedit_find(pse, file, value) >= 0)
        {
            snprintf(err, errsize, "%s already has a project %s",
                     pse->files[file].label, value);
            return -1;
        }
        nfedit_replace_text_(pse, file,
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
    return nfedit_put_(pse, file, "project", project, key, value, err,
                       errsize);
}

const char *nfedit_key(int key)
{
    return key >= 0 && key < NF_NKEYS ? nfedit_keys_[key] : "";
}

int nfedit_set_node(nfedit *pse, int file, int key, const char *value,
                    char *err, size_t errsize)
{
    if (!nfedit_file_ok_(pse, file, err, errsize))
        return -1;
    if (key < 0 || key >= NF_NKEYS)
    {
        snprintf(err, errsize, "no such setting");
        return -1;
    }
    return nfedit_put_(pse, file, "node", "", nfedit_keys_[key], value, err,
                       errsize);
}

int nfedit_add(nfedit *pse, int file, const char *name, const char *repo,
               char *err, size_t errsize)
{
    char *text;

    if (!nfedit_file_ok_(pse, file, err, errsize) ||
        !nfedit_name_ok_(name, err, errsize))
        return -1;
    if (nfedit_find(pse, file, name) >= 0)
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
    nfedit_replace_text_(pse, file, text);
    return 0;
}

int nfedit_remove(nfedit *pse, int file, const char *project, char *err,
                  size_t errsize)
{
    if (!nfedit_file_ok_(pse, file, err, errsize))
        return -1;
    if (nfedit_find(pse, file, project) < 0)
    {
        snprintf(err, errsize, "no project %s in %s", project,
                 pse->files[file].label);
        return -1;
    }
    nfedit_replace_text_(pse, file,
                         conf_text_drop(pse->files[file].text, "project",
                                        project));
    return 0;
}

int nfedit_dirty(const nfedit *pse, int file)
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

int nfedit_save(nfedit *pse, char *err, size_t errsize)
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

int nfedit_reload(nfedit *pse, char *err, size_t errsize)
{
    nfedit fresh;
    char *pdir = hx_strdup(pse->dir);
    int rc = nfedit_open(&fresh, pdir, err, errsize);

    free(pdir);
    if (rc != 0)
        return -1;
    nfedit_close(pse);
    *pse = fresh;
    return 0;
}
