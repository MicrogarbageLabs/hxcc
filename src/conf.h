/*
 * conf.h - the hx config syntax (design §5.1), for every hxcc file.
 *
 *     # a comment: '#' at the start of a line, or after whitespace
 *     name = microgarbage
 *     [stage linux]                  a section: a kind and a name
 *     run  = make clean ; make test  keys repeat, in order; ';' is text
 *
 * Keys before the first section are in section 0, whose kind and name are
 * "". A value is everything after the '=', trimmed.
 */
#ifndef HXCC_CONF_H
#define HXCC_CONF_H

#include <stddef.h>

typedef struct conf_kv
{
    char *key;
    char *value;
    int line;
} conf_kv;

typedef struct conf_sec
{
    char *kind;
    char *name;
    int line;
    conf_kv *kv;
    int nkv;
} conf_sec;

typedef struct conf
{
    char *path;          /* for messages */
    conf_sec *secs;      /* secs[0]: the keys before any section */
    int nsecs;
} conf;

/* 0 on success; else -1 and "path:line: why" in err. */
int conf_parse(const char *text, const char *path, conf *pconf, char *err,
               size_t errsize);
int conf_load(const char *path, conf *pconf, char *err, size_t errsize);
void conf_free(conf *pconf);

/* The last value of key in a section, or NULL. */
const char *conf_get(const conf_sec *psec, const char *key);

/* The first section of this kind and name (name NULL: any), or NULL. */
const conf_sec *conf_find(const conf *pconf, const char *kind,
                          const char *name);

/*
 * Editing a file's text one key or section at a time, keeping its
 * spacing and comments (the command panel writes node files this way).
 * kind NULL: the keys before any section. Each returns new text.
 *
 * conf_text_set: key set to value. The key's first line keeps its spacing
 * and its comment and gets the new value; its other lines go. A new key
 * goes after the section's last setting. value NULL or "": every line of
 * the key goes. A missing section is added at the end.
 */
char *conf_text_set(const char *text, const char *kind, const char *name,
                    const char *key, const char *value);

/* The section's header line is renamed: [kind name] becomes [kind newname]. */
char *conf_text_rename(const char *text, const char *kind, const char *name,
                       const char *newname);

/* The section goes: its header, its lines, and the comment lines right
 * above the header (with no blank line between), which belong to it. */
char *conf_text_drop(const char *text, const char *kind, const char *name);

/* Whether the text has the section. */
int conf_text_has(const char *text, const char *kind, const char *name);

/* Splits a value at whitespace; the words are new strings in pvec. */
struct hx_vec;
void conf_words(const char *value, struct hx_vec *pvec);

#endif
