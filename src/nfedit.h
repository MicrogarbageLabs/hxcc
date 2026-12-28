/*
 * nfedit.h - editing a folder of node files, their [node] settings and
 * their projects: what the command panel's Nodes page changes.
 *
 * The node files (hxcc.node and each nodes/<name>/hxcc.node)
 * are held as text. An edit changes one key or one [project] section of one
 * file, keeping its spacing and comments (conf_text_*), and then every
 * node is checked the way hxcc reads it (nodeconf_load_text): the shared
 * file with each node over it, or the shared file alone when there are
 * no nodes. Nothing is written until nfedit_save, which refuses while a
 * check fails or when a file changed on disk since it was read.
 *
 * A project's section lives in one file. A node's [project x]
 * replaces the shared one of the same name for that node only. A [node] key
 * is by itself: one a node's file doesn't have comes from the shared file.
 */
#ifndef HXCC_NFEDIT_H
#define HXCC_NFEDIT_H

#include <stddef.h>

/* The [node] settings, in the order nodeconf.h lists them. */
enum
{
    NF_NAME,
    NF_SLOTS,
    NF_LABELS,
    NF_SHELL,
    NF_POLL,
    NF_HXCI,
    NF_KEEP,
    NF_NKEYS
};

typedef struct nf_file
{
    char *path;          /* where it is written */
    char *label;         /* "hxcc.node", "nodes/win02-a" */
    char *nodename;      /* NULL: the shared file */
    char *text;          /* as edited */
    char *saved;         /* as read or last written */
    int exists;          /* on disk */
    char *node[NF_NKEYS];    /* its [node] values; NULL: the key is not there */
} nf_file;

typedef struct nf_project
{
    char *name;
    int file;            /* the file its section is in */
    char *repo;          /* as written; "" when the key is not there */
    char *branch;
    char *pipeline;
} nf_project;

typedef struct nfedit
{
    char *dir;
    nf_file *files;      /* files[0]: hxcc.node; then nodes, by name */
    int nfiles;
    nf_project *projects;    /* each file's, in file order, then as written */
    int nprojects;
    char check[256];     /* "" when every node reads; else why not */
} nfedit;

/* Reads an hxcc folder. 0 on success, else -1 and why in err. */
int nfedit_open(nfedit *pse, const char *dir, char *err, size_t errsize);
void nfedit_close(nfedit *pse);

/* The project of that name in that file, or -1. */
int nfedit_find(const nfedit *pse, int file, const char *name);

/*
 * Sets one key of a project: "name" (renames its section), "repo",
 * "branch" or "pipeline" ("" takes the key out: the default). 0 on
 * success, else -1 and why in err (and nothing changed).
 */
int nfedit_set(nfedit *pse, int file, const char *project, const char *key,
               const char *value, char *err, size_t errsize);

/* The key's name in the file: "slots". */
const char *nfedit_key(int key);

/* Sets one [node] key (NF_*) of a file; "" takes it out, so the node gets
 * the shared file's or the default. Returns as nfedit_set does. */
int nfedit_set_node(nfedit *pse, int file, int key, const char *value,
                    char *err, size_t errsize);

/* A new [project name] at the end of a file, with repo = repo (it may be
 * left for later: the check says so). */
int nfedit_add(nfedit *pse, int file, const char *name, const char *repo,
               char *err, size_t errsize);

int nfedit_remove(nfedit *pse, int file, const char *project, char *err,
                  size_t errsize);

/* Whether a file (-1: any) has changes not yet written. */
int nfedit_dirty(const nfedit *pse, int file);

/* Writes the changed files (each to a temporary, then renamed over). */
int nfedit_save(nfedit *pse, char *err, size_t errsize);

/* Reads every file again, dropping what was not saved. */
int nfedit_reload(nfedit *pse, char *err, size_t errsize);

#endif
