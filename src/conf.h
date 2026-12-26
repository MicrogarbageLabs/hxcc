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

/* Splits a value at whitespace; the words are new strings in pvec. */
struct hx_vec;
void conf_words(const char *value, struct hx_vec *pvec);

#endif
