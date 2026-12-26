/*
 * stedit.h - editing a station's projects: what the command panel's
 * Station page changes.
 *
 * The station's files (hxcc.station and each instances/<name>/hxcc.station)
 * are held as text. An edit changes one key or one [project] section of one
 * file, keeping its spacing and comments (conf_text_*), and then every
 * station is checked the way hxcc reads it (station_load_text): the shared
 * file with each instance over it, or the shared file alone when there are
 * no instances. Nothing is written until stedit_save, which refuses while a
 * check fails or when a file changed on disk since it was read.
 *
 * A project's section lives in one file. An instance's [project x]
 * replaces the shared one of the same name for that instance only.
 */
#ifndef HXCC_STEDIT_H
#define HXCC_STEDIT_H

#include <stddef.h>

typedef struct se_file
{
    char *path;          /* where it is written */
    char *label;         /* "hxcc.station", "instances/win02-a" */
    char *instance;      /* NULL: the shared file */
    char *text;          /* as edited */
    char *saved;         /* as read or last written */
    int exists;          /* on disk */
} se_file;

typedef struct se_project
{
    char *name;
    int file;            /* the file its section is in */
    char *repo;          /* as written; "" when the key is not there */
    char *branch;
    char *pipeline;
} se_project;

typedef struct stedit
{
    char *dir;
    se_file *files;      /* files[0]: hxcc.station; then instances, by name */
    int nfiles;
    se_project *projects;    /* each file's, in file order, then as written */
    int nprojects;
    char check[256];     /* "" when every station reads; else why not */
} stedit;

/* Reads a station folder. 0 on success, else -1 and why in err. */
int stedit_open(stedit *pse, const char *dir, char *err, size_t errsize);
void stedit_close(stedit *pse);

/* The project of that name in that file, or -1. */
int stedit_find(const stedit *pse, int file, const char *name);

/*
 * Sets one key of a project: "name" (renames its section), "repo",
 * "branch" or "pipeline" ("" takes the key out: the default). 0 on
 * success, else -1 and why in err (and nothing changed).
 */
int stedit_set(stedit *pse, int file, const char *project, const char *key,
               const char *value, char *err, size_t errsize);

/* A new [project name] at the end of a file, with repo = repo (it may be
 * left for later: the check says so). */
int stedit_add(stedit *pse, int file, const char *name, const char *repo,
               char *err, size_t errsize);

int stedit_remove(stedit *pse, int file, const char *project, char *err,
                  size_t errsize);

/* Whether a file (-1: any) has changes not yet written. */
int stedit_dirty(const stedit *pse, int file);

/* Writes the changed files (each to a temporary, then renamed over). */
int stedit_save(stedit *pse, char *err, size_t errsize);

/* Reads every file again, dropping what was not saved. */
int stedit_reload(stedit *pse, char *err, size_t errsize);

#endif
