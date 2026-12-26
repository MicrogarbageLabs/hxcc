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

/* ---- editing text (conf.h) ---------------------------------------------- */

/* Whether a line is a section header; if so its kind and name, trimmed. */
static int conf_line_header_(const char *pline, char **pkind, char **pname)
{
    const char *pend = conf_comment_(pline, pline + strlen(pline));
    const char *pclose;
    char *pinner;
    char *pspace;

    while (*pline && conf_space_(*pline))
        pline++;
    while (pend > pline && conf_space_(pend[-1]))
        pend--;
    if (pline == pend || *pline != '[')
        return 0;
    pclose = (const char *)memchr(pline, ']', (size_t)(pend - pline));
    if (!pclose || pclose + 1 != pend)
        return 0;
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
    *pkind = pinner;
    *pname = hx_strdup(pspace);
    return 1;
}

static int conf_line_is_(const char *pline, const char *kind,
                         const char *name)
{
    char *pkind;
    char *pname;
    int same;

    if (!conf_line_header_(pline, &pkind, &pname))
        return 0;
    same = strcmp(pkind, kind) == 0 && strcmp(pname, name) == 0;
    free(pkind);
    free(pname);
    return same;
}

/* Blank, or only a comment. */
static int conf_line_empty_(const char *pline)
{
    const char *pend = conf_comment_(pline, pline + strlen(pline));

    while (pline < pend && conf_space_(*pline))
        pline++;
    return pline == pend;
}

/* The line's key if it is "key = value", else NULL (a new string). */
static char *conf_line_key_(const char *pline)
{
    const char *pend = conf_comment_(pline, pline + strlen(pline));
    const char *peq;
    char *pkind;
    char *pname;

    if (conf_line_empty_(pline))
        return NULL;
    if (conf_line_header_(pline, &pkind, &pname))
    {
        free(pkind);
        free(pname);
        return NULL;
    }
    peq = (const char *)memchr(pline, '=', (size_t)(pend - pline));
    return peq ? conf_trim_(pline, peq) : NULL;
}

/*
 * Where a section is: *phead its header's line (-1 for the top keys), its
 * lines from *phead + 1 up to *pend, the next header or the end. 0 if it
 * is not there (the top keys always are).
 */
static int conf_find_lines_(const hx_vec *plines, const char *kind,
                            const char *name, int *phead, int *pend)
{
    char *pkind;
    char *pname;
    int i;

    *phead = -1;
    if (kind)
    {
        for (i = 0; i < plines->count; i++)
        {
            if (conf_line_is_((const char *)plines->items[i], kind, name))
                break;
        }
        if (i == plines->count)
            return 0;
        *phead = i;
    }
    for (i = *phead + 1; i < plines->count; i++)
    {
        if (conf_line_header_((const char *)plines->items[i], &pkind,
                              &pname))
        {
            free(pkind);
            free(pname);
            break;
        }
    }
    *pend = i;
    return 1;
}

static void conf_lines_insert_(hx_vec *plines, int at, char *pline)
{
    hx_vec_push(plines, NULL);
    memmove(&plines->items[at + 1], &plines->items[at],
            (size_t)(plines->count - 1 - at) * sizeof plines->items[0]);
    plines->items[at] = pline;
}

static void conf_lines_drop_(hx_vec *plines, int at, int n)
{
    int i;

    for (i = at; i < at + n; i++)
        free(plines->items[i]);
    memmove(&plines->items[at], &plines->items[at + n],
            (size_t)(plines->count - at - n) * sizeof plines->items[0]);
    plines->count -= n;
}

static char *conf_lines_text_(hx_vec *plines)
{
    hx_buf buf = { 0 };
    int i;

    hx_buf_add(&buf, "");
    for (i = 0; i < plines->count; i++)
    {
        hx_buf_add(&buf, (const char *)plines->items[i]);
        hx_buf_add(&buf, "\n");
    }
    hx_vec_free(plines);
    return buf.data;
}

static char *conf_header_(const char *kind, const char *name)
{
    return *name ? hx_printf("[%s %s]", kind, name) : hx_printf("[%s]", kind);
}

/* The line with its value replaced: the spacing before the value and the
 * comment after it stay. */
static char *conf_line_with_(const char *pline, const char *value)
{
    const char *peq = strchr(pline, '=');
    const char *pvalue = peq + 1;
    const char *pcomment;
    const char *pgap;
    int pad;

    while (*pvalue == ' ' || *pvalue == '\t')
        pvalue++;
    pcomment = conf_comment_(pvalue, pvalue + strlen(pvalue));
    if (!*pcomment)
        return hx_printf("%.*s%s", (int)(pvalue - pline), pline, value);
    /* Keep the comment's column when the value fits before it. */
    pgap = pcomment;
    while (pgap > pvalue && conf_space_(pgap[-1]))
        pgap--;
    pad = (int)(pcomment - pvalue) - (int)strlen(value);
    if (pgap == pvalue || pad < 1)
        pad = 1;
    return hx_printf("%.*s%s%*s%s", (int)(pvalue - pline), pline, value, pad,
                     "", pcomment);
}

char *conf_text_set(const char *text, const char *kind, const char *name,
                    const char *key, const char *value)
{
    hx_vec lines = { 0 };
    int head;
    int end;
    int first = -1;
    int at;
    int i;
    char *pkey;
    char *pline;

    if (!value)
        value = "";
    hx_split_lines(text, &lines);
    if (!conf_find_lines_(&lines, kind, name, &head, &end))
    {
        if (*value)
        {
            if (lines.count && !conf_line_empty_(
                                   (const char *)lines.items[lines.count - 1]))
                hx_vec_push(&lines, hx_strdup(""));
            hx_vec_push(&lines, conf_header_(kind, name));
            hx_vec_push(&lines, hx_printf("%s = %s", key, value));
        }
        return conf_lines_text_(&lines);
    }
    for (i = head + 1; i < end; i++)
    {
        pkey = conf_line_key_((const char *)lines.items[i]);
        if (!pkey)
            continue;
        if (strcmp(pkey, key) == 0)
        {
            if (first < 0 && *value)
                first = i;
            else
            {
                conf_lines_drop_(&lines, i--, 1);
                end--;
            }
        }
        free(pkey);
    }
    if (first >= 0)
    {
        pline = conf_line_with_((const char *)lines.items[first], value);
        free(lines.items[first]);
        lines.items[first] = pline;
    }
    else if (*value)
    {
        /* After the last setting, not the blank or comment lines that
         * lead into the next section. */
        at = end;
        while (at > head + 1 &&
               conf_line_empty_((const char *)lines.items[at - 1]))
            at--;
        if (at == head + 1 && head < 0)
            at = end;    /* only comments at the top: after them */
        conf_lines_insert_(&lines, at, hx_printf("%s = %s", key, value));
    }
    return conf_lines_text_(&lines);
}

char *conf_text_rename(const char *text, const char *kind, const char *name,
                       const char *newname)
{
    hx_vec lines = { 0 };
    int head;
    int end;
    const char *pline;
    const char *pstart;
    const char *pclose;
    char *pnew;

    hx_split_lines(text, &lines);
    if (kind && conf_find_lines_(&lines, kind, name, &head, &end))
    {
        /* The spacing before the [ and the comment after the ] stay. */
        pline = (const char *)lines.items[head];
        pstart = strchr(pline, '[');
        pclose = strchr(pstart, ']');
        pnew = conf_header_(kind, newname);
        lines.items[head] = hx_printf("%.*s%s%s", (int)(pstart - pline), pline,
                                      pnew, pclose + 1);
        free(pnew);
        free((char *)pline);
    }
    return conf_lines_text_(&lines);
}

/* Only whitespace. */
static int conf_line_blank_(const char *pline)
{
    while (*pline && conf_space_(*pline))
        pline++;
    return !*pline;
}

/* Only a comment. */
static int conf_line_comment_(const char *pline)
{
    return conf_line_empty_(pline) && !conf_line_blank_(pline);
}

char *conf_text_drop(const char *text, const char *kind, const char *name)
{
    hx_vec lines = { 0 };
    int head;
    int end;
    int from;
    int to;

    hx_split_lines(text, &lines);
    if (kind && conf_find_lines_(&lines, kind, name, &head, &end))
    {
        /* Its comments right above it go with it; the comments right
         * above the next header stay with that one. */
        from = head;
        while (from > 0 &&
               conf_line_comment_((const char *)lines.items[from - 1]))
            from--;
        to = end;
        if (end < lines.count)
        {
            while (to > head + 1 &&
                   conf_line_comment_((const char *)lines.items[to - 1]))
                to--;
        }
        conf_lines_drop_(&lines, from, to - from);
        /* One blank line where it was at most, and none at the ends. */
        while (from > 0 && from < lines.count &&
               conf_line_blank_((const char *)lines.items[from - 1]) &&
               conf_line_blank_((const char *)lines.items[from]))
            conf_lines_drop_(&lines, from, 1);
        while (from == 0 && lines.count &&
               conf_line_blank_((const char *)lines.items[0]))
            conf_lines_drop_(&lines, 0, 1);
        while (lines.count &&
               conf_line_blank_((const char *)lines.items[lines.count - 1]))
            conf_lines_drop_(&lines, lines.count - 1, 1);
    }
    return conf_lines_text_(&lines);
}

int conf_text_has(const char *text, const char *kind, const char *name)
{
    hx_vec lines = { 0 };
    int head;
    int end;
    int has;

    hx_split_lines(text, &lines);
    has = conf_find_lines_(&lines, kind, name, &head, &end);
    hx_vec_free(&lines);
    return has;
}
