/*
 * vcs.h - running programs, and version control through its own tool
 * (design §7). git first: each project has a mirror (git clone --mirror)
 * in the instance's repos/ folder. Polling is a fetch into the mirror; the
 * branches, a pipeline at any revision and the commits between two
 * revisions all come from it, and job checkouts clone from it, so the
 * remote is asked once per poll.
 */
#ifndef HXCC_VCS_H
#define HXCC_VCS_H

#include <stddef.h>

#include "util.h"

/*
 * Runs argv with stdout and stderr into out_path, for up to timeout_ms.
 * env: "NAME=value" entries added, NULL-terminated, or NULL. Returns the
 * exit code; -1 if it could not start, -2 if it timed out or hxcc was
 * interrupted (it is killed), -3 if it died of a signal.
 */
int proc_run(const char *const *argv, const char *const *env,
             const char *out_path, long timeout_ms, char *err,
             size_t errsize);

/* The same, and what it printed (NULL if it could not start). */
char *proc_capture(const char *const *argv, const char *out_path,
                   long timeout_ms, int *pcode);

/* Room for a revision and its NUL: git's SHA-1 (40 hex digits) or SHA-256
 * (64) object names. */
#define VCS_REV 65

/* Whether text is a whole git object name. */
int vcs_is_rev(const char *text, size_t len);

typedef struct vcs_head
{
    char *branch;
    char rev[VCS_REV];
} vcs_head;

typedef struct vcs_commit
{
    char rev[VCS_REV];
    char *email;
    char *name;
    long long time;      /* seconds since 1970 */
    char *subject;
} vcs_commit;

/*
 * Brings the mirror up to date: clones it the first time. tmp is a file
 * for the tool's output. 0 on success, else -1 and the tool's words in err.
 */
int vcs_update(const char *url, const char *mirror, const char *tmp,
               char *err, size_t errsize);

/* The branches and their revisions (vcs_head *, freed by vcs_heads_free). */
int vcs_heads(const char *mirror, const char *tmp, hx_vec *pheads);
void vcs_heads_free(hx_vec *pheads);

/* The branch the repository's HEAD names, or NULL. */
char *vcs_default_branch(const char *mirror, const char *tmp);

/* A file at a revision, or NULL. */
char *vcs_show(const char *mirror, const char *rev, const char *path,
               const char *tmp);

/*
 * Commits reachable from to and not from from (from NULL: only to), newest
 * first, at most max (vcs_commit *, freed by vcs_commits_free).
 */
int vcs_log(const char *mirror, const char *from, const char *to, int max,
            const char *tmp, hx_vec *pcommits);
void vcs_commits_free(hx_vec *pcommits);

#endif
