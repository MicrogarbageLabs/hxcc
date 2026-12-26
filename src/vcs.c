/* vcs.c - running programs, and git through its own tool; see vcs.h. */
#include "vcs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "plat.h"

/* git never stops to ask for a password: a poll that needs one fails. */
static const char *const vcs_env_[] = { "GIT_TERMINAL_PROMPT=0",
                                        "GIT_ASKPASS=echo", "LC_ALL=C",
                                        NULL };

int proc_run(const char *const *argv, const char *const *env,
             const char *out_path, long timeout_ms, char *err,
             size_t errsize)
{
    plat_spawn_opts opts;
    plat_proc *pproc;
    plat_exit ex;
    int done;

    memset(&opts, 0, sizeof opts);
    opts.argv = argv;
    opts.env = env;
    opts.out_path = out_path;
    opts.err_path = out_path;
    pproc = plat_spawn(&opts, err, errsize);
    if (!pproc)
        return -1;
    done = plat_wait(pproc, timeout_ms, &ex);
    if (!done)
    {
        plat_kill(pproc);
        plat_wait(pproc, -1, &ex);
        plat_proc_free(pproc);
        snprintf(err, errsize, "%s did not finish in %ld s", argv[0],
                 timeout_ms / 1000);
        return -2;
    }
    plat_proc_free(pproc);
    if (ex.signaled)
    {
        snprintf(err, errsize, "%s died of signal %d", argv[0], ex.signal);
        return -3;
    }
    return (int)ex.code;
}

char *proc_capture(const char *const *argv, const char *out_path,
                   long timeout_ms, int *pcode)
{
    char err[256];
    char *text;

    *pcode = proc_run(argv, vcs_env_, out_path, timeout_ms, err, sizeof err);
    if (*pcode == -1)
        return NULL;
    text = hx_read_file(out_path, NULL);
    plat_remove(out_path);
    return text ? text : hx_strdup("");
}

/* The tool's last words into err, for the message. */
static void vcs_why_(const char *what, const char *out, char *err,
                     size_t errsize)
{
    size_t len = strlen(out);
    size_t start;

    while (len > 0 && (out[len - 1] == '\n' || out[len - 1] == '\r'))
        len--;
    start = len > 300 ? len - 300 : 0;
    snprintf(err, errsize, "%s: %.*s", what, (int)(len - start), out + start);
}

int vcs_is_rev(const char *text, size_t len)
{
    size_t i;

    if (len != 40 && len != 64)
        return 0;
    for (i = 0; i < len; i++)
    {
        if (!((text[i] >= '0' && text[i] <= '9') ||
              (text[i] >= 'a' && text[i] <= 'f')))
            return 0;
    }
    return 1;
}

int vcs_update(const char *url, const char *mirror, const char *tmp,
               char *err, size_t errsize)
{
    const char *clone[] = { "git", "clone", "--mirror", "--quiet", url,
                            mirror, NULL };
    const char *fetch[] = { "git", "--git-dir", mirror, "fetch", "--prune",
                            "--quiet", "origin", NULL };
    char *pparent;
    char *pout;
    int code;

    if (plat_is_dir(mirror))
    {
        pout = proc_capture(fetch, tmp, 10L * 60 * 1000, &code);
        if (code != 0)
        {
            vcs_why_("git fetch", pout ? pout : "cannot run git", err,
                     errsize);
            free(pout);
            return -1;
        }
        free(pout);
        return 0;
    }
    pparent = hx_path_parent(mirror);
    plat_mkdirs(pparent);
    free(pparent);
    pout = proc_capture(clone, tmp, 60L * 60 * 1000, &code);
    if (code != 0)
    {
        vcs_why_("git clone", pout ? pout : "cannot run git", err, errsize);
        free(pout);
        plat_rmtree(mirror);
        return -1;
    }
    free(pout);
    return 0;
}

int vcs_heads(const char *mirror, const char *tmp, hx_vec *pheads)
{
    const char *argv[] = { "git",          "--git-dir", mirror, "for-each-ref",
                           "--format=%(objectname) %(refname:strip=2)",
                           "refs/heads", NULL };
    hx_vec lines = { 0 };
    vcs_head *phead;
    const char *pline;
    const char *pspace;
    char *pout;
    int code;
    int i;

    pout = proc_capture(argv, tmp, 60000, &code);
    if (!pout || code != 0)
    {
        free(pout);
        return -1;
    }
    hx_split_lines(pout, &lines);
    free(pout);
    for (i = 0; i < lines.count; i++)
    {
        pline = (const char *)lines.items[i];
        pspace = strchr(pline, ' ');
        if (!pspace || !vcs_is_rev(pline, (size_t)(pspace - pline)) ||
            !pspace[1])
            continue;
        phead = (vcs_head *)hx_calloc(1, sizeof *phead);
        memcpy(phead->rev, pline, (size_t)(pspace - pline));
        phead->branch = hx_strdup(pspace + 1);
        hx_vec_push(pheads, phead);
    }
    hx_vec_free(&lines);
    return 0;
}

void vcs_heads_free(hx_vec *pheads)
{
    int i;

    for (i = 0; i < pheads->count; i++)
        free(((vcs_head *)pheads->items[i])->branch);
    hx_vec_free(pheads);
}

/* The output's first line, trimmed, or NULL if the tool failed. */
static char *vcs_line_(const char *const *argv, const char *tmp)
{
    char *pout;
    char *pend;
    int code;

    pout = proc_capture(argv, tmp, 60000, &code);
    if (!pout || code != 0)
    {
        free(pout);
        return NULL;
    }
    pend = pout + strcspn(pout, "\r\n");
    *pend = '\0';
    if (!*pout)
    {
        free(pout);
        return NULL;
    }
    return pout;
}

char *vcs_default_branch(const char *mirror, const char *tmp)
{
    const char *argv[] = { "git", "--git-dir", mirror, "symbolic-ref",
                           "--short", "HEAD", NULL };

    return vcs_line_(argv, tmp);
}

char *vcs_show(const char *mirror, const char *rev, const char *path,
               const char *tmp)
{
    char *pspec = hx_printf("%s:%s", rev, path);
    const char *argv[] = { "git", "--git-dir", mirror, "show", pspec, NULL };
    char *pout;
    int code;

    argv[4] = pspec;
    pout = proc_capture(argv, tmp, 60000, &code);
    free(pspec);
    if (pout && code != 0)
    {
        free(pout);
        return NULL;
    }
    return pout;
}

int vcs_log(const char *mirror, const char *from, const char *to, int max,
            const char *tmp, hx_vec *pcommits)
{
    char *prange = from ? hx_printf("%s..%s", from, to) : hx_strdup(to);
    char *pmax = hx_printf("--max-count=%d", max);
    const char *argv[] = { "git",  "--git-dir", mirror, "log",
                           "--format=%H%x1f%ae%x1f%an%x1f%ct%x1f%s",
                           NULL, NULL, "--", NULL };
    hx_vec lines = { 0 };
    vcs_commit *pc;
    char *pfield[5];
    char *pout;
    char *p;
    int code;
    int i;
    int f;

    argv[5] = pmax;
    argv[6] = prange;
    pout = proc_capture(argv, tmp, 60000, &code);
    free(prange);
    free(pmax);
    if (!pout || code != 0)
    {
        free(pout);
        return -1;
    }
    hx_split_lines(pout, &lines);
    free(pout);
    for (i = 0; i < lines.count; i++)
    {
        p = (char *)lines.items[i];
        for (f = 0; f < 5; f++)
        {
            pfield[f] = p;
            p = f < 4 ? strchr(p, '\x1f') : NULL;
            if (f < 4 && !p)
                break;
            if (p)
                *p++ = '\0';
        }
        if (f < 5 || !vcs_is_rev(pfield[0], strlen(pfield[0])))
            continue;
        pc = (vcs_commit *)hx_calloc(1, sizeof *pc);
        memcpy(pc->rev, pfield[0], strlen(pfield[0]));
        pc->email = hx_strdup(pfield[1]);
        pc->name = hx_strdup(pfield[2]);
        pc->time = hx_text_ll(pfield[3], 0);
        pc->subject = hx_strdup(pfield[4]);
        hx_vec_push(pcommits, pc);
    }
    hx_vec_free(&lines);
    return 0;
}

void vcs_commits_free(hx_vec *pcommits)
{
    vcs_commit *pc;
    int i;

    for (i = 0; i < pcommits->count; i++)
    {
        pc = (vcs_commit *)pcommits->items[i];
        free(pc->email);
        free(pc->name);
        free(pc->subject);
    }
    hx_vec_free(pcommits);
}
