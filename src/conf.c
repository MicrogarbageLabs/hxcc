/* conf.c - the hx config syntax; see conf.h. */
#include "conf.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "util.h"

static int conf_space_(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v';
}

static char *conf_trim_(const char *pstart, const char *pend)
{
    while (pstart < pend && conf_space_(*pstart))
        pstart++;
    while (pend > pstart && conf_space_(pend[-1]))
        pend--;
    return hx_strndup(pstart, (size_t)(pend - pstart));
}

static conf_sec *conf_add_sec_(conf *pconf, const char *kind,
                               const char *name, int line)
{
    conf_sec *psec;

    pconf->secs = (conf_sec *)hx_realloc(
        pconf->secs, (size_t)(pconf->nsecs + 1) * sizeof *pconf->secs);
    psec = &pconf->secs[pconf->nsecs++];
    memset(psec, 0, sizeof *psec);
    psec->kind = hx_strdup(kind);
    psec->name = hx_strdup(name);
    psec->line = line;
    return psec;
}

static void conf_add_kv_(conf_sec *psec, char *key, char *value, int line)
{
    psec->kv = (conf_kv *)hx_realloc(psec->kv,
                                     (size_t)(psec->nkv + 1) *
                                         sizeof *psec->kv);
    psec->kv[psec->nkv].key = key;
    psec->kv[psec->nkv].value = value;
    psec->kv[psec->nkv].line = line;
    psec->nkv++;
}

/* Where the line's comment starts, or its end. */
static const char *conf_comment_(const char *pline, const char *pend)
{
    const char *p;

    for (p = pline; p < pend; p++)
    {
        if (*p == '#' && (p == pline || conf_space_(p[-1])))
            return p;
    }
    return pend;
}

int conf_parse(const char *text, const char *path, conf *pconf, char *err,
               size_t errsize)
{
    const char *pline = text;
    const char *peol;
    const char *pend;
    const char *peq;
    const char *pclose;
    conf_sec *psec;
    char *pinner;
    char *pspace;
    char *key;
    int line = 0;

    memset(pconf, 0, sizeof *pconf);
    pconf->path = hx_strdup(path ? path : "(text)");
    psec = conf_add_sec_(pconf, "", "", 0);
    while (*pline)
    {
        line++;
        peol = strchr(pline, '\n');
        if (!peol)
            peol = pline + strlen(pline);
        pend = conf_comment_(pline, peol);
        while (pline < pend && conf_space_(*pline))
            pline++;
        while (pend > pline && conf_space_(pend[-1]))
            pend--;
        if (pline == pend)
        {
            /* blank, or only a comment */
        }
        else if (*pline == '[')
        {
            pclose = (const char *)memchr(pline, ']', (size_t)(pend - pline));
            if (!pclose || pclose + 1 != pend)
            {
                snprintf(err, errsize, "%s:%d: a section is [kind name]",
                         pconf->path, line);
                conf_free(pconf);
                return -1;
            }
            pinner = conf_trim_(pline + 1, pclose);
            pspace = pinner;
            while (*pspace && !conf_space_(*pspace))
                pspace++;
            if (*pspace)
            {
                *pspace++ = '\0';
                while (conf_space_(*pspace))
                    pspace++;
            }
            if (!*pinner)
            {
                free(pinner);
                snprintf(err, errsize, "%s:%d: a section needs a kind",
                         pconf->path, line);
                conf_free(pconf);
                return -1;
            }
            psec = conf_add_sec_(pconf, pinner, pspace, line);
            free(pinner);
        }
        else
        {
            peq = (const char *)memchr(pline, '=', (size_t)(pend - pline));
            if (!peq)
            {
                snprintf(err, errsize, "%s:%d: expected key = value",
                         pconf->path, line);
                conf_free(pconf);
                return -1;
            }
            key = conf_trim_(pline, peq);
            if (!*key)
            {
                free(key);
                snprintf(err, errsize, "%s:%d: a key is missing before '='",
                         pconf->path, line);
                conf_free(pconf);
                return -1;
            }
            conf_add_kv_(psec, key, conf_trim_(peq + 1, pend), line);
        }
        pline = *peol ? peol + 1 : peol;
    }
    return 0;
}

int conf_load(const char *path, conf *pconf, char *err, size_t errsize)
{
    char *text = hx_read_file(path, NULL);
    int rc;

    if (!text)
    {
        memset(pconf, 0, sizeof *pconf);
        snprintf(err, errsize, "cannot read %s", path);
        return -1;
    }
    rc = conf_parse(text, path, pconf, err, errsize);
    free(text);
    return rc;
}

void conf_free(conf *pconf)
{
    int i;
    int k;

    for (i = 0; i < pconf->nsecs; i++)
    {
        for (k = 0; k < pconf->secs[i].nkv; k++)
        {
            free(pconf->secs[i].kv[k].key);
            free(pconf->secs[i].kv[k].value);
        }
        free(pconf->secs[i].kv);
        free(pconf->secs[i].kind);
        free(pconf->secs[i].name);
    }
    free(pconf->secs);
    free(pconf->path);
    memset(pconf, 0, sizeof *pconf);
}

const char *conf_get(const conf_sec *psec, const char *key)
{
    int k;

    if (!psec)
        return NULL;
    for (k = psec->nkv - 1; k >= 0; k--)
    {
        if (strcmp(psec->kv[k].key, key) == 0)
            return psec->kv[k].value;
    }
    return NULL;
}

const conf_sec *conf_find(const conf *pconf, const char *kind,
                          const char *name)
{
    int i;

    for (i = 0; i < pconf->nsecs; i++)
    {
        if (strcmp(pconf->secs[i].kind, kind) == 0 &&
            (!name || strcmp(pconf->secs[i].name, name) == 0))
            return &pconf->secs[i];
    }
    return NULL;
}

void conf_words(const char *value, hx_vec *pvec)
{
    const char *p = value;
    const char *pstart;

    while (p && *p)
    {
        while (conf_space_(*p))
            p++;
        pstart = p;
        while (*p && !conf_space_(*p))
            p++;
        if (p > pstart)
            hx_vec_push(pvec, hx_strndup(pstart, (size_t)(p - pstart)));
    }
}
