/*
 * run_tests_hxcc: the daemon's self-tests, on hxci's own harness.
 *
 * The parsers are tested on text. The node is tested whole, in-process:
 * real git repositories made in the test's folder, the node's own sh
 * steps, and a stand-in hxci (a shell script) that records how it was
 * called and answers with a summary. Those need git and sh; without them
 * (a Windows machine without MSYS2) the node tests skip.
 */
#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#define HXTESTS_SUITE "hxcc"
#define HXTESTS_IMPLEMENTATION
#include "hxtests.h"

#include <stdlib.h>
#include <string.h>

#include "conf.h"
#include "json.h"
#include "node.h"
#include "plat.h"
#include "nodeconf.h"
#include "nfedit.h"
#include "util.h"
#include "vcs.h"

/* -- conf ---------------------------------------------------------------- */

HXTEST(conf_syntax)
{
    conf cf;
    char err[256];
    const char *text = "# a comment\n"
                       "name = demo   # trailing comment\n"
                       "url = http://x/#anchor\n"
                       "\n"
                       "[stage linux]\n"
                       "  run = make clean ; make test\n"
                       "run=second\n"
                       "empty =\n"
                       "[trigger]\n"
                       "commit = main\r\n";

    HXREQUIRE_EQ_INT(conf_parse(text, "t", &cf, err, sizeof err), 0);
    HXREQUIRE_EQ_INT(cf.nsecs, 3);
    HXCHECK_EQ_STR(conf_get(&cf.secs[0], "name"), "demo");
    HXCHECK_EQ_STR(conf_get(&cf.secs[0], "url"), "http://x/#anchor");
    HXCHECK_EQ_STR(cf.secs[1].kind, "stage");
    HXCHECK_EQ_STR(cf.secs[1].name, "linux");
    HXREQUIRE_EQ_INT(cf.secs[1].nkv, 3);
    /* ';' is text (design §5.1): the command stays whole. */
    HXCHECK_EQ_STR(cf.secs[1].kv[0].value, "make clean ; make test");
    HXCHECK_EQ_STR(cf.secs[1].kv[1].value, "second");
    HXCHECK_EQ_INT(cf.secs[1].kv[1].line, 7);
    HXCHECK_EQ_STR(conf_get(&cf.secs[1], "run"), "second");
    HXCHECK_EQ_STR(conf_get(&cf.secs[1], "empty"), "");
    HXCHECK_EQ_STR(cf.secs[2].kind, "trigger");
    HXCHECK_EQ_STR(cf.secs[2].name, "");
    HXCHECK_EQ_STR(conf_get(&cf.secs[2], "commit"), "main");
    HXCHECK(conf_find(&cf, "stage", "linux") == &cf.secs[1]);
    HXCHECK(conf_find(&cf, "stage", "mac") == NULL);
    conf_free(&cf);
}

HXTEST(conf_errors)
{
    conf cf;
    char err[256];

    HXCHECK_EQ_INT(conf_parse("just words\n", "f", &cf, err, sizeof err), -1);
    HXCHECK_EQ_STR(err, "f:1: expected key = value");
    HXCHECK_EQ_INT(conf_parse("a = 1\n[stage x\n", "f", &cf, err, sizeof err),
                   -1);
    HXCHECK_EQ_STR(err, "f:2: a section is [kind name]");
    HXCHECK_EQ_INT(conf_parse("= 1\n", "f", &cf, err, sizeof err), -1);
    HXCHECK_EQ_INT(conf_parse("[ ]\n", "f", &cf, err, sizeof err), -1);
}

HXTEST(durations)
{
    HXCHECK_EQ_INT(conf_duration("90"), 90);
    HXCHECK_EQ_INT(conf_duration("90s"), 90);
    HXCHECK_EQ_INT(conf_duration("3m"), 180);
    HXCHECK_EQ_INT(conf_duration("2h"), 7200);
    HXCHECK_EQ_INT(conf_duration("0"), 0);
    HXCHECK_EQ_INT(conf_duration(""), -1);
    HXCHECK_EQ_INT(conf_duration("m"), -1);
    HXCHECK_EQ_INT(conf_duration("3x"), -1);
    HXCHECK_EQ_INT(conf_duration("3mm"), -1);
    HXCHECK_EQ_INT(conf_duration("-1"), -1);
}

/* -- pipeline ------------------------------------------------------------ */

static const char pipeline_text_[] =
    "name  = microgarbage\n"
    "with  = hxci\n"
    "[trigger]\n"
    "commit   = main feature/*\n"
    "quiet    = 3m\n"
    "upstream = hxci\n"
    "nightly  = 02:00 23:59\n"
    "[stage linux]\n"
    "on    = linux x86_64\n"
    "env   = ASAN_OPTIONS=detect_leaks=1\n"
    "run   = ci/build.sh guests\n"
    "hxci  = run\n"
    "keep  = build/**\n"
    "timeout = 90m\n"
    "[stage windows]\n"
    "after = linux\n"
    "on    = windows\n"
    "take  = linux\n"
    "hxci  = run --config hxci-windows.toml\n";

HXTEST(pipeline_full)
{
    pipeline pl;
    char err[256];

    HXREQUIRE_EQ_INT(pipeline_parse(pipeline_text_, ".hxcc", &pl, err,
                                    sizeof err),
                     0);
    HXCHECK_EQ_STR(pl.name, "microgarbage");
    HXREQUIRE_EQ_INT(pl.with.count, 1);
    HXCHECK_EQ_STR((char *)pl.with.items[0], "hxci");
    HXREQUIRE_EQ_INT(pl.commit.count, 2);
    HXCHECK_EQ_STR((char *)pl.commit.items[1], "feature/*");
    HXCHECK_EQ_INT(pl.quiet_s, 180);
    HXCHECK_EQ_STR((char *)pl.upstream.items[0], "hxci");
    HXREQUIRE_EQ_INT(pl.nnightly, 2);
    HXCHECK_EQ_INT(pl.nightly[0], 120);
    HXCHECK_EQ_INT(pl.nightly[1], 23 * 60 + 59);
    HXREQUIRE_EQ_INT(pl.nstages, 2);
    HXCHECK_EQ_STR(pl.stages[0].name, "linux");
    HXCHECK_EQ_INT(pl.stages[0].on.count, 2);
    HXCHECK_EQ_INT(pl.stages[0].timeout_s, 90 * 60);
    HXREQUIRE_EQ_INT(pl.stages[0].nsteps, 2);
    HXCHECK_EQ_INT(pl.stages[0].steps[0].kind, STEP_RUN);
    HXCHECK_EQ_INT(pl.stages[0].steps[1].kind, STEP_HXCI);
    HXCHECK_EQ_STR(pl.stages[0].steps[1].text, "run");
    HXCHECK_EQ_STR((char *)pl.stages[0].env.items[0],
                   "ASAN_OPTIONS=detect_leaks=1");
    HXCHECK_EQ_INT(pl.stages[1].timeout_s, 3600);
    HXCHECK_EQ_STR((char *)pl.stages[1].after.items[0], "linux");
    HXCHECK_EQ_INT(pipeline_stage(&pl, "windows"), 1);
    HXCHECK_EQ_INT(pipeline_stage(&pl, "mac"), -1);
    pipeline_free(&pl);
}

/* Each bad pipeline, and the start of what hxcc says about it. */
HXTEST(pipeline_errors)
{
    static const struct
    {
        const char *text;
        const char *says;
    } cases[] = {
        { "name = x\n", "p: no [stage]" },
        { "[stage a]\non = x\n", "p:1: [stage a] has no run" },
        { "[stage a]\nrun = x\nbogus = 1\n", "p:3: [stage a] has no key bogus" },
        { "[stage a]\nrun = x\n[stage a]\nrun = y\n", "p:3: a second [stage a]" },
        { "[stage a]\nafter = b\nrun = x\n", "p: [stage a] after = b: no such" },
        { "[stage a]\nafter = b\nrun = x\n[stage b]\nafter = a\nrun = y\n",
          "p: the stages' after = lines make a cycle" },
        { "[trigger]\nnightly = 25:00\n[stage a]\nrun = x\n",
          "p:2: nightly = HH:MM" },
        { "[trigger]\nquiet = soon\n[stage a]\nrun = x\n", "p:2: quiet = a" },
        { "[trigger]\nat = 0 2 * * *\n[stage a]\nrun = x\n",
          "p:2: at = is not built yet" },
        { "[stage a]\nenv = novalue\nrun = x\n", "p:2: env = NAME=value" },
        { "[stage a]\ntimeout = 0\nrun = x\n", "p:2: timeout = a duration" },
        { "[deploy]\n", "p:1: no section [deploy]" },
        { "stages = 3\n[stage a]\nrun = x\n", "p:1: no key stages" },
    };
    pipeline pl;
    char err[256];
    size_t i;

    for (i = 0; i < sizeof cases / sizeof cases[0]; i++)
    {
        err[0] = '\0';
        HXCHECK_EQ_INT(pipeline_parse(cases[i].text, "p", &pl, err,
                                      sizeof err),
                       -1);
        if (strncmp(err, cases[i].says, strlen(cases[i].says)) != 0)
        {
            hxtests_note("case %d says: %s", (int)i, err);
            HXCHECK(!"the message starts as expected");
        }
    }
}

/* -- node files -------------------------------------------------------- */

static char *test_path_(const char *name)
{
    char cwd[4096];
    char *pdir;
    char *ppath;

    HXREQUIRE_EQ_INT(plat_getcwd(cwd, sizeof cwd), 0);
    pdir = hx_path_abs(cwd, hxtests_dir());
    ppath = name ? hx_path_join(pdir, name) : hx_strdup(pdir);
    free(pdir);
    return ppath;
}

static void test_write_(const char *dir, const char *name, const char *text)
{
    char *ppath = hx_path_join(dir, name);
    char *pparent = hx_path_parent(ppath);

    plat_mkdirs(pparent);
    HXREQUIRE_EQ_INT(hx_write_file(ppath, text), 0);
    free(pparent);
    free(ppath);
}

HXTEST(nodeconf_layering)
{
    char *pdir = test_path_(NULL);
    char err[512];
    nodeconf st;
    hx_vec want = { 0 };

    test_write_(pdir, "hxcc.node",
                "[node]\n"
                "name = shared\n"
                "slots = 3\n"
                "labels = windows msys2\n"
                "poll = 2m\n"
                "[project a]\n"
                "repo = git https://example.com/a.git\n"
                "[project b]\n"
                "repo = git https://example.com/b.git\n"
                "branch = trunk\n"
                "pipeline = file:pipes/b.hxcc\n");
    test_write_(pdir, "nodes/win02-a/hxcc.node",
                "[node]\n"
                "name = win02-a\n"
                "labels = windows msys2 msvc\n"
                "[project a]   # replaces the shared one\n"
                "repo = git https://example.com/a-fork.git\n");

    HXREQUIRE_EQ_INT(nodeconf_load(pdir, NULL, &st, err, sizeof err), 0);
    HXCHECK_EQ_STR(st.name, "shared");
    HXCHECK_EQ_INT(st.slots, 3);
    HXCHECK_EQ_INT(st.poll_s, 120);
    HXCHECK_EQ_STR(st.shell, "sh");
    HXCHECK_EQ_INT(st.nprojects, 2);
    HXCHECK_EQ_STR(st.dir, pdir);
    HXREQUIRE(nodeconf_project(&st, "b") != NULL);
    HXCHECK_EQ_STR(nodeconf_project(&st, "b")->branch, "trunk");
    HXCHECK_EQ_INT(nodeconf_project(&st, "b")->pipeline_file, 1);
    HXCHECK(strstr(nodeconf_project(&st, "b")->pipeline, "pipes/b.hxcc") !=
            NULL);
    HXCHECK_EQ_STR(nodeconf_project(&st, "a")->pipeline, ".hxcc");
    nodeconf_free(&st);

    HXREQUIRE_EQ_INT(nodeconf_load(pdir, "win02-a", &st, err, sizeof err), 0);
    HXCHECK_EQ_STR(st.name, "win02-a");
    HXCHECK_EQ_INT(st.slots, 3);   /* from the shared file */
    HXCHECK_EQ_INT(st.labels.count, 3);
    HXCHECK(strstr(st.dir, "nodes/win02-a") != NULL);
    HXREQUIRE_EQ_INT(st.nprojects, 2);
    HXCHECK_EQ_STR(nodeconf_project(&st, "a")->url,
                   "https://example.com/a-fork.git");
    hx_vec_push(&want, hx_strdup("msvc"));
    HXCHECK(nodeconf_has_labels(&st, &want));
    hx_vec_push(&want, hx_strdup("linux"));
    HXCHECK(!nodeconf_has_labels(&st, &want));
    hx_vec_free(&want);
    nodeconf_free(&st);

    HXCHECK_EQ_INT(nodeconf_load(pdir, "nope", &st, err, sizeof err), -1);
    free(pdir);
}

HXTEST(nodeconf_errors)
{
    char *pdir = test_path_(NULL);
    char err[512];
    nodeconf st;

    HXCHECK_EQ_INT(nodeconf_load(pdir, NULL, &st, err, sizeof err), -1);
    HXCHECK(strstr(err, "no node file") != NULL);
    test_write_(pdir, "hxcc.node", "[project a]\nrepo = https://x\n");
    HXCHECK_EQ_INT(nodeconf_load(pdir, NULL, &st, err, sizeof err), -1);
    HXCHECK(strstr(err, "repo = <vcs> <url>") != NULL);
    test_write_(pdir, "hxcc.node", "[project a]\nrepo = svn https://x\n");
    HXCHECK_EQ_INT(nodeconf_load(pdir, NULL, &st, err, sizeof err), -1);
    HXCHECK(strstr(err, "svn is not supported yet") != NULL);
    test_write_(pdir, "hxcc.node", "[node]\nslots = 0\n");
    HXCHECK_EQ_INT(nodeconf_load(pdir, NULL, &st, err, sizeof err), -1);
    test_write_(pdir, "hxcc.node", "[node]\nslots = 2x\n");
    HXCHECK_EQ_INT(nodeconf_load(pdir, NULL, &st, err, sizeof err), -1);
    test_write_(pdir, "hxcc.node", "[node]\nkeep = lots\n");
    HXCHECK_EQ_INT(nodeconf_load(pdir, NULL, &st, err, sizeof err), -1);
    HXCHECK(strstr(err, "keep = lots") != NULL);
    test_write_(pdir, "hxcc.node", "[node]\nkeep = 50\nslots = 256\n");
    HXREQUIRE_EQ_INT(nodeconf_load(pdir, NULL, &st, err, sizeof err), 0);
    HXCHECK_EQ_INT(st.keep, 50);
    HXCHECK_EQ_INT(st.slots, 256);
    nodeconf_free(&st);
    free(pdir);
}

/* -- editing text and node files (the panel's Nodes page) -------- */

static const char edit_text_[] =
    "# the build farm\n"
    "[node]\n"
    "name = root\n"
    "\n"
    "# the operating system\n"
    "[project os]\n"
    "repo   = git https://example.com/os.git   # the main one\n"
    "branch = main\n"
    "\n"
    "# runs the tests\n"
    "[project hxci]\n"
    "repo = git https://example.com/hxci.git\n";

HXTEST(conf_text_edits)
{
    char *t;
    char *u;

    /* A value changes in place: its spacing and comment stay. */
    t = conf_text_set(edit_text_, "project", "os", "repo",
                      "git https://example.com/os2.git");
    HXCHECK(strstr(t, "repo   = git https://example.com/os2.git  # the main one\n") != NULL);
    HXCHECK(strstr(t, "# the build farm\n") == t);
    free(t);
    /* A value too long for the comment's column keeps one space. */
    t = conf_text_set(edit_text_, "project", "os", "repo",
                      "git https://example.com/a/much/longer/address.git");
    HXCHECK(strstr(t, "address.git # the main one\n") != NULL);
    free(t);
    /* A new key goes after the section's last setting, before the blank
     * line and the comment that lead into the next section. */
    t = conf_text_set(edit_text_, "project", "os", "pipeline", "file:os.hxcc");
    HXCHECK(strstr(t, "branch = main\npipeline = file:os.hxcc\n\n# runs the tests\n") != NULL);
    free(t);
    /* "" takes a key out. */
    t = conf_text_set(edit_text_, "project", "os", "branch", "");
    HXCHECK(strstr(t, "branch") == NULL);
    HXCHECK(strstr(t, "# the main one\n\n# runs the tests\n") != NULL);
    free(t);
    /* A section that isn't there goes at the end. */
    t = conf_text_set(edit_text_, "project", "hxui", "repo", "git https://x/hxui.git");
    HXCHECK(strstr(t, "hxci.git\n\n[project hxui]\nrepo = git https://x/hxui.git\n") != NULL);
    HXCHECK(conf_text_has(t, "project", "hxui"));
    free(t);
    /* Renaming keeps the header's comment. */
    t = conf_text_set("[project a]  # mine\nrepo = git x\n", "project", "a", "branch", "dev");
    u = conf_text_rename(t, "project", "a", "b");
    HXCHECK_EQ_STR(u, "[project b]  # mine\nrepo = git x\nbranch = dev\n");
    free(u);
    free(t);
    /* Dropping a section takes its own comment, leaves the next one's. */
    t = conf_text_drop(edit_text_, "project", "os");
    HXCHECK_EQ_STR(t, "# the build farm\n[node]\nname = root\n\n"
                      "# runs the tests\n[project hxci]\n"
                      "repo = git https://example.com/hxci.git\n");
    free(t);
    t = conf_text_drop(edit_text_, "project", "hxci");
    HXCHECK(strstr(t, "runs the tests") == NULL);
    HXCHECK(strstr(t, "branch = main\n") != NULL);
    HXCHECK(t[strlen(t) - 2] != '\n');   /* no blank line left at the end */
    free(t);
    /* Unknown sections: the text as it was. */
    t = conf_text_drop(edit_text_, "project", "nope");
    HXCHECK_EQ_STR(t, edit_text_);
    free(t);
    HXCHECK(!conf_text_has(edit_text_, "project", "nope"));
    /* Every edit still parses. */
    {
        conf cf;
        char err[256];

        t = conf_text_set(edit_text_, NULL, NULL, "top", "1");
        HXCHECK_EQ_INT(conf_parse(t, "t", &cf, err, sizeof err), 0);
        HXCHECK_EQ_STR(conf_get(&cf.secs[0], "top"), "1");
        conf_free(&cf);
        free(t);
    }
}

HXTEST(nfedit_projects)
{
    char *pdir = test_path_(NULL);
    char err[512];
    char *text;
    nfedit se;
    nodeconf st;

    test_write_(pdir, "hxcc.node", edit_text_);
    test_write_(pdir, "nodes/win02-a/hxcc.node",
                "[node]\nname = win02-a\n");
    HXREQUIRE_EQ_INT(nfedit_open(&se, pdir, err, sizeof err), 0);
    HXREQUIRE_EQ_INT(se.nfiles, 2);
    HXCHECK_EQ_STR(se.files[1].label, "nodes/win02-a");
    HXREQUIRE_EQ_INT(se.nprojects, 2);
    HXCHECK_EQ_STR(se.projects[0].name, "os");
    HXCHECK_EQ_STR(se.projects[0].branch, "main");
    HXCHECK_EQ_STR(se.projects[1].pipeline, "");
    HXCHECK_EQ_STR(se.check, "");
    HXCHECK(!nfedit_dirty(&se, -1));

    /* Edits: values, a rename, a new project, one removed. */
    HXCHECK_EQ_INT(nfedit_set(&se, 0, "os", "branch", "  release  ", err, sizeof err), 0);
    HXCHECK_EQ_STR(se.projects[nfedit_find(&se, 0, "os")].branch, "release");
    HXCHECK_EQ_INT(nfedit_set(&se, 0, "os", "name", "kernel", err, sizeof err), 0);
    HXCHECK(nfedit_find(&se, 0, "os") < 0);
    HXCHECK(nfedit_find(&se, 0, "kernel") >= 0);
    HXCHECK_EQ_INT(nfedit_set(&se, 0, "kernel", "name", "hxci", err, sizeof err), -1);
    HXCHECK(strstr(err, "already has a project hxci") != NULL);
    HXCHECK_EQ_INT(nfedit_set(&se, 0, "kernel", "name", "two words", err, sizeof err), -1);
    HXCHECK_EQ_INT(nfedit_set(&se, 0, "kernel", "branch", "a # b", err, sizeof err), -1);
    HXCHECK_EQ_INT(nfedit_set(&se, 0, "kernel", "slots", "2", err, sizeof err), -1);

    /* A new project in the node: incomplete until its address is in. */
    HXCHECK_EQ_INT(nfedit_add(&se, 1, "tools", "", err, sizeof err), 0);
    HXCHECK(strstr(se.check, "repo = <vcs> <url>") != NULL);
    HXCHECK_EQ_INT(nfedit_save(&se, err, sizeof err), -1);
    HXCHECK(strstr(err, "not saved") != NULL);
    HXCHECK_EQ_INT(nfedit_set(&se, 1, "tools", "repo", "svn https://x/tools", err, sizeof err), 0);
    HXCHECK(strstr(se.check, "svn is not supported yet") != NULL);
    HXCHECK_EQ_INT(nfedit_set(&se, 1, "tools", "repo", "git https://x/tools.git", err, sizeof err), 0);
    HXCHECK_EQ_STR(se.check, "");
    HXCHECK_EQ_INT(nfedit_remove(&se, 0, "hxci", err, sizeof err), 0);
    HXCHECK_EQ_INT(nfedit_remove(&se, 0, "hxci", err, sizeof err), -1);
    HXCHECK(nfedit_dirty(&se, 0) && nfedit_dirty(&se, 1));

    /* Saved: the files read as the node reads them, comments kept. */
    HXREQUIRE_EQ_INT(nfedit_save(&se, err, sizeof err), 0);
    HXCHECK(!nfedit_dirty(&se, -1));
    text = hx_read_file(se.files[0].path, NULL);
    HXREQUIRE(text != NULL);
    HXCHECK_EQ_STR(text, "# the build farm\n[node]\nname = root\n\n"
                         "# the operating system\n[project kernel]\n"
                         "repo   = git https://example.com/os.git   # the main one\n"
                         "branch = release\n");
    free(text);
    HXREQUIRE_EQ_INT(nodeconf_load(pdir, "win02-a", &st, err, sizeof err), 0);
    HXCHECK_EQ_INT(st.nprojects, 2);
    HXCHECK(nodeconf_project(&st, "tools") != NULL);
    HXCHECK(nodeconf_project(&st, "kernel") != NULL);
    nodeconf_free(&st);

    /* A file changed by someone else is not written over. */
    HXCHECK_EQ_INT(nfedit_set(&se, 0, "kernel", "branch", "main", err, sizeof err), 0);
    test_write_(pdir, "hxcc.node", "# hand edited\n[project x]\nrepo = git y\n");
    HXCHECK_EQ_INT(nfedit_save(&se, err, sizeof err), -1);
    HXCHECK(strstr(err, "changed on disk") != NULL);
    HXREQUIRE_EQ_INT(nfedit_reload(&se, err, sizeof err), 0);
    HXCHECK(nfedit_find(&se, 0, "x") >= 0);
    HXCHECK(!nfedit_dirty(&se, -1));
    nfedit_close(&se);

    HXCHECK_EQ_INT(nfedit_open(&se, "/no/such/folder", err, sizeof err), -1);
    free(pdir);
}

HXTEST(nfedit_settings)
{
    char *pdir = test_path_(NULL);
    char err[512];
    char *text;
    nfedit se;
    nodeconf st;

    test_write_(pdir, "hxcc.node",
                "[node]\nslots  = 2   # cores / 4\npoll = 2m\n\n"
                "[project a]\nrepo = git x\n");
    test_write_(pdir, "nodes/win02-a/hxcc.node",
                "[node]\nname = win02-a\nlabels =\n");
    test_write_(pdir, "nodes/win02-b/hxcc.node", "# nothing of its own\n");
    HXREQUIRE_EQ_INT(nfedit_open(&se, pdir, err, sizeof err), 0);
    HXREQUIRE_EQ_INT(se.nfiles, 3);
    HXCHECK_EQ_STR(nfedit_key(NF_KEEP), "keep");
    HXCHECK_EQ_STR(se.files[0].node[NF_SLOTS], "2");
    HXCHECK(se.files[0].node[NF_KEEP] == NULL);
    HXCHECK(se.files[1].node[NF_SLOTS] == NULL);
    HXCHECK_EQ_STR(se.files[1].node[NF_LABELS], "");   /* there, but empty */
    HXCHECK(se.files[2].node[NF_NAME] == NULL);

    /* A value in place, a new key, a key in a file without [node]. */
    HXCHECK_EQ_INT(nfedit_set_node(&se, 0, NF_SLOTS, " 4 ", err, sizeof err), 0);
    HXCHECK_EQ_STR(se.files[0].node[NF_SLOTS], "4");
    HXCHECK_EQ_INT(nfedit_set_node(&se, 1, NF_LABELS, "windows msvc", err, sizeof err), 0);
    HXCHECK_EQ_INT(nfedit_set_node(&se, 2, NF_SLOTS, "8", err, sizeof err), 0);
    HXCHECK_EQ_STR(se.check, "");
    /* Taken out again: the default. */
    HXCHECK_EQ_INT(nfedit_set_node(&se, 0, NF_POLL, "", err, sizeof err), 0);
    HXCHECK(se.files[0].node[NF_POLL] == NULL);

    /* What hxcc wouldn't read: the check says whose, and Save refuses. */
    HXCHECK_EQ_INT(nfedit_set_node(&se, 2, NF_KEEP, "lots", err, sizeof err), 0);
    HXCHECK_EQ_STR(se.check, "win02-b: [node] keep = lots: 1 to 1000000");
    HXCHECK_EQ_INT(nfedit_save(&se, err, sizeof err), -1);
    HXCHECK_EQ_INT(nfedit_set_node(&se, 2, NF_KEEP, "", err, sizeof err), 0);
    HXCHECK_EQ_STR(se.check, "");
    HXCHECK_EQ_INT(nfedit_set_node(&se, 0, NF_SHELL, "sh # x", err, sizeof err), -1);
    HXCHECK_EQ_INT(nfedit_set_node(&se, 0, NF_NKEYS, "x", err, sizeof err), -1);
    HXCHECK_EQ_INT(nfedit_set_node(&se, 9, NF_SLOTS, "1", err, sizeof err), -1);

    HXREQUIRE_EQ_INT(nfedit_save(&se, err, sizeof err), 0);
    text = hx_read_file(se.files[0].path, NULL);
    HXREQUIRE(text != NULL);
    HXCHECK_EQ_STR(text, "[node]\nslots  = 4   # cores / 4\n\n"
                         "[project a]\nrepo = git x\n");
    free(text);
    nfedit_close(&se);
    HXREQUIRE_EQ_INT(nodeconf_load(pdir, "win02-a", &st, err, sizeof err), 0);
    HXCHECK_EQ_INT(st.slots, 4);         /* the shared one */
    HXCHECK_EQ_INT(st.labels.count, 2);
    HXCHECK_EQ_INT(st.poll_s, 60);
    nodeconf_free(&st);
    HXREQUIRE_EQ_INT(nodeconf_load(pdir, "win02-b", &st, err, sizeof err), 0);
    HXCHECK_EQ_STR(st.name, "win02-b");  /* the folder's */
    HXCHECK_EQ_INT(st.slots, 8);
    nodeconf_free(&st);
    free(pdir);
}

/* -- the node, whole ----------------------------------------------------- */

/* Runs a shell command (sh -c) in dir; its exit code. */
static int test_sh_(const char *dir, const char *script)
{
    char *pcmd = hx_printf("cd \"$T_DIR\" && %s", script);
    char *penv = hx_printf("T_DIR=%s", dir);
    const char *argv[] = { "sh", "-c", NULL, NULL };
    const char *env[] = { NULL, "GIT_AUTHOR_NAME=Dana",
                          "GIT_AUTHOR_EMAIL=dana@example.com",
                          "GIT_COMMITTER_NAME=Dana",
                          "GIT_COMMITTER_EMAIL=dana@example.com", NULL };
    char *plog = hx_path_join(dir, "../sh.log");
    char err[256];
    int code;

    argv[2] = pcmd;
    env[0] = penv;
    code = proc_run(argv, env, plog, 60000, err, sizeof err);
    if (code != 0)
    {
        char *text = hx_read_file(plog, NULL);

        hxtests_note("%s: exit %d: %s", script, code, text ? text : err);
        free(text);
    }
    free(plog);
    free(pcmd);
    free(penv);
    return code;
}

static void test_need_tools_(void)
{
    char *pdir = test_path_(NULL);

    if (test_sh_(pdir, "git --version") != 0)
        hxtests_skip("needs sh and git");
    free(pdir);
}

/* A stand-in hxci: records its arguments, reads what to answer from the
 * project's checkout (hxci-says: pass, or a failing test's name). */
static const char fake_hxci_[] =
    "#!/bin/sh\n"
    "echo \"$@\" > \"$HXCC_JOB/hxci-args\"\n"
    "says=$(cat hxci-says)\n"
    "if [ \"$says\" = pass ]; then\n"
    "  echo '{\"counts\":{\"pass\":2,\"fail\":0},\"tests\":["
    "{\"id\":\"s/a\",\"status\":\"pass\"},{\"id\":\"s/b\",\"status\":\"pass\"}]}'\n"
    "  echo 'hxci: 2 passed' >&2\n"
    "  exit 0\n"
    "fi\n"
    "echo '{\"counts\":{\"pass\":1,\"fail\":1,\"flaky\":1},\"tests\":["
    "{\"id\":\"s/a\",\"status\":\"flaky\"},"
    "{\"id\":\"'\"$says\"'\",\"status\":\"fail\"}]}'\n"
    "exit 1\n";

/* The repositories (app with lib beside it), and node files over them. */
static char *test_setup_(int slots)
{
    char *proot = test_path_(NULL);
    char *premote = hx_path_join(proot, "remote");
    char *pnode = hx_path_join(proot, "node");
    char *pnodefile;
    char *phxci = hx_path_join(proot, "fake-hxci");

    test_write_(premote, "lib/lib.c", "int lib(void) { return 42; }\n");
    test_write_(premote, "app/hxci-says", "pass\n");
    test_write_(premote, "app/.hxcc",
                "name = app\n"
                "with = lib\n"
                "[trigger]\n"
                "commit = main\n"
                "[stage build]\n"
                "run = test -f ../lib/lib.c ; echo built > built.txt\n"
                "[stage test]\n"
                "after = build\n"
                "env = GREETING=hi there\n"
                "run = test \"$GREETING\" = \"hi there\" && test -f built.txt\n"
                "hxci = run --config x.toml\n"
                "[stage docs]\n"
                "after = test\n"
                "on = linux\n"
                "run = echo docs\n");
    HXREQUIRE_EQ_INT(test_sh_(premote, "cd lib && git init -q -b main && "
                                       "git add . && git commit -qm lib"),
                     0);
    HXREQUIRE_EQ_INT(test_sh_(premote, "cd app && git init -q -b main && "
                                       "git add . && git commit -qm app"),
                     0);
    test_write_(proot, "fake-hxci", fake_hxci_);
    HXREQUIRE_EQ_INT(test_sh_(proot, "chmod +x fake-hxci"), 0);
    pnodefile = hx_printf("[node]\n"
                         "name = t\n"
                         "slots = %d\n"
                         "labels = linux\n"
                         "hxci = %s\n"
                         "[project app]\n"
                         "repo = git %s/app\n"
                         "[project lib]\n"
                         "repo = git %s/lib\n",
                         slots, phxci, premote, premote);
    test_write_(pnode, "hxcc.node", pnodefile);
    free(pnodefile);
    free(phxci);
    free(premote);
    free(proot);
    return pnode;
}

static node *test_open_(const char *dir)
{
    nodeconf st;
    node *pnode;
    char err[512];

    HXREQUIRE_EQ_INT(nodeconf_load(dir, NULL, &st, err, sizeof err), 0);
    pnode = node_open(&st, 0, err, sizeof err);
    if (!pnode)
        hxtests_note("%s", err);
    HXREQUIRE(pnode != NULL);
    return pnode;
}

static int test_wait_(node *pnode, int run)
{
    double give_up = plat_now_ms() + 60000;
    int result;

    while ((result = node_run_result(pnode, run)) < 0)
    {
        HXREQUIRE(plat_now_ms() < give_up);
        node_tick(pnode, 0);
        plat_sleep_ms(10);
    }
    return result;
}

/* The history's jobs, oldest first (hx_json *). */
static void test_history_(const char *dir, hx_vec *pjobs)
{
    char *ppath = hx_path_join(dir, "history.jsonl");
    char *text = hx_read_file(ppath, NULL);
    hx_vec lines = { 0 };
    char err[128];
    int i;

    HXREQUIRE(text != NULL);
    hx_split_lines(text, &lines);
    for (i = 0; i < lines.count; i++)
        hx_vec_push(pjobs, hx_json_parse((char *)lines.items[i], err,
                                         sizeof err));
    hx_vec_free(&lines);
    free(ppath);
    free(text);
}

static void test_history_free_(hx_vec *pjobs)
{
    int i;

    for (i = 0; i < pjobs->count; i++)
        hx_json_free((hx_json *)pjobs->items[i]);
    free(pjobs->items);
    memset(pjobs, 0, sizeof *pjobs);
}

static const hx_json *test_job_(const hx_vec *pjobs, const char *stage,
                                int nth)
{
    int i;

    for (i = 0; i < pjobs->count; i++)
    {
        const char *pstage = hx_json_str((hx_json *)pjobs->items[i], "stage");

        if (pstage && strcmp(pstage, stage) == 0 && nth-- == 0)
            return (const hx_json *)pjobs->items[i];
    }
    return NULL;
}

static char *test_read_(const char *dir, const char *name)
{
    char *ppath = hx_path_join(dir, name);
    char *text = hx_read_file(ppath, NULL);

    free(ppath);
    return text;
}

HXTEST(node_manual_run, .timeout_ms = 120000)
{
    char *pdir;
    char *text;
    node *pnode;
    hx_vec jobs = { 0 };
    const hx_json *pjob;
    char err[512];
    int run;

    test_need_tools_();
    pdir = test_setup_(2);
    pnode = test_open_(pdir);
    HXCHECK_EQ_INT(node_queue(pnode, "nope", NULL, TRIG_MANUAL, err,
                              sizeof err),
                   -1);
    HXCHECK_EQ_INT(node_queue(pnode, "app", "nope", TRIG_MANUAL, err,
                              sizeof err),
                   -1);
    HXCHECK_EQ_STR(err, "app has no branch nope");
    run = node_queue(pnode, "app", NULL, TRIG_MANUAL, err, sizeof err);
    HXREQUIRE(run > 0);
    HXCHECK_EQ_INT(test_wait_(pnode, run), JOB_PASSED);
    HXCHECK(!node_busy(pnode));
    node_close(pnode);

    test_history_(pdir, &jobs);
    HXREQUIRE_EQ_INT(jobs.count, 3);
    /* In order: each stage waits for the one it comes after. */
    HXCHECK_EQ_STR(hx_json_str(jobs.items[0], "stage"), "build");
    HXCHECK_EQ_STR(hx_json_str(jobs.items[1], "stage"), "test");
    HXCHECK_EQ_STR(hx_json_str(jobs.items[2], "stage"), "docs");
    pjob = test_job_(&jobs, "test", 0);
    HXREQUIRE(pjob != NULL);
    HXCHECK_EQ_STR(hx_json_str(pjob, "state"), "passed");
    HXCHECK_EQ_STR(hx_json_str(pjob, "trigger"), "manual");
    HXCHECK_EQ_STR(hx_json_str(pjob, "branch"), "main");
    HXCHECK_EQ_INT((int)hx_json_num(pjob, "tests", 0), 2);
    HXCHECK(hx_json_num(pjob, "started", 0) >= hx_json_num(pjob, "queued", 1));

    /* hxci got what hxcc adds (design §6.4), then the step's own words; a
     * manual run is neither --affected nor nightly. */
    text = test_read_(pdir, "jobs/2/hxci-args");
    HXREQUIRE(text != NULL);
    HXCHECK(strstr(text, "--temp ") != NULL);
    HXCHECK(strstr(text, "work/app/temp") != NULL);
    HXCHECK(strstr(text, "--junit ") != NULL);
    HXCHECK(strstr(text, "--events ") != NULL);
    HXCHECK(strstr(text, "--json run --config x.toml") != NULL);
    HXCHECK(strstr(text, "--affected") == NULL);
    free(text);
    text = test_read_(pdir, "jobs/2/job.log");
    HXREQUIRE(text != NULL);
    HXCHECK(strstr(text, "== [1/4] check out app") != NULL);
    HXCHECK(strstr(text, "== [2/4] check out lib") != NULL);
    HXCHECK(strstr(text, "hxci: 2 passed") != NULL);
    HXCHECK(strstr(text, "== exit 0") != NULL);
    free(text);
    text = test_read_(pdir, "work/app/src/app/built.txt");
    HXCHECK(text != NULL);
    free(text);
    text = test_read_(pdir, "jobs/1/rev.lib");
    HXCHECK(text != NULL && strlen(text) >= 40);
    free(text);
    test_history_free_(&jobs);
    free(pdir);
}

HXTEST(node_commit_trigger, .timeout_ms = 120000)
{
    char *pdir;
    char *premote;
    char *text;
    node *pnode;
    hx_vec jobs = { 0 };
    const hx_json *pjob;
    char err[512];
    char first[VCS_REV];
    double give_up;
    int run;

    test_need_tools_();
    pdir = test_setup_(1);
    premote = hx_path_join(pdir, "../remote/app");
    pnode = test_open_(pdir);
    run = node_queue(pnode, "app", NULL, TRIG_MANUAL, err, sizeof err);
    HXREQUIRE(run > 0);
    HXREQUIRE_EQ_INT(test_wait_(pnode, run), JOB_PASSED);
    text = test_read_(pdir, "jobs/1/rev.app");
    HXREQUIRE(text != NULL);
    snprintf(first, sizeof first, "%.*s", (int)strcspn(text, "\r\n"), text);
    free(text);

    /* A commit that breaks a test: the poll sees it, the run is queued
     * (quiet is 0), hxci is asked only for what it affects, and the one
     * commit since the last pass is the suspect. */
    HXREQUIRE_EQ_INT(test_sh_(premote, "echo s/broken > hxci-says && "
                                       "git commit -qam 'break s/broken'"),
                     0);
    HXREQUIRE_EQ_INT(node_poll(pnode, "app", 1, err, sizeof err), 0);
    give_up = plat_now_ms() + 60000;
    while (node_busy(pnode) || plat_now_ms() < give_up - 59000)
    {
        HXREQUIRE(plat_now_ms() < give_up);
        node_tick(pnode, 1);
        plat_sleep_ms(10);
    }
    node_close(pnode);

    test_history_(pdir, &jobs);
    pjob = test_job_(&jobs, "test", 1);
    HXREQUIRE(pjob != NULL);
    HXCHECK_EQ_STR(hx_json_str(pjob, "trigger"), "commit");
    HXCHECK_EQ_STR(hx_json_str(pjob, "state"), "failed");
    HXCHECK_EQ_STR(hx_json_str(pjob, "why"), "hxci: 1 test failed");
    HXCHECK_EQ_INT((int)hx_json_num(pjob, "failed", 0), 1);
    HXCHECK_EQ_INT((int)hx_json_num(pjob, "flaky", 0), 1);
    HXREQUIRE(hx_json_get(pjob, "failures") != NULL);
    HXREQUIRE_EQ_INT(hx_json_get(pjob, "failures")->count, 1);
    HXCHECK_EQ_STR(hx_json_get(pjob, "failures")->items[0]->string,
                   "s/broken");
    HXREQUIRE(hx_json_str(pjob, "suspects") != NULL);
    HXCHECK(strstr(hx_json_str(pjob, "suspects"), "Dana <dana@example.com>") !=
            NULL);
    HXREQUIRE_EQ_INT(hx_json_get(pjob, "commits")->count, 1);
    HXCHECK_EQ_STR(hx_json_str(hx_json_get(pjob, "commits")->items[0],
                               "subject"),
                   "break s/broken");
    /* docs comes after test, which failed. */
    pjob = test_job_(&jobs, "docs", 1);
    HXREQUIRE(pjob != NULL);
    HXCHECK_EQ_STR(hx_json_str(pjob, "state"), "skipped");

    text = test_read_(pdir, "jobs/5/hxci-args");
    HXREQUIRE(text != NULL);
    HXCHECK(strstr(text, "--affected --since ") != NULL);
    HXCHECK(strstr(text, first) != NULL);
    free(text);

    /* The heads are kept: a node opened again starts where this one was. */
    text = test_read_(pdir, "heads");
    HXREQUIRE(text != NULL);
    HXCHECK(strstr(text, "app main ") != NULL);
    HXCHECK(strstr(text, "lib main ") != NULL);
    free(text);
    test_history_free_(&jobs);
    free(premote);
    free(pdir);
}

HXTEST(node_failures, .timeout_ms = 120000)
{
    char *pdir;
    char *premote;
    node *pnode;
    hx_vec jobs = { 0 };
    char err[512];
    int run;

    test_need_tools_();
    pdir = test_setup_(1);
    premote = hx_path_join(pdir, "../remote/app");

    /* A failing step stops the stage; the stages after it are skipped; a
     * label no node here has is an error, not a wait forever. */
    test_write_(premote, ".hxcc",
                "[stage build]\n"
                "run = echo one ; false\n"
                "run = echo never > never.txt\n"
                "[stage after]\n"
                "after = build\n"
                "run = true\n"
                "[stage gpu]\n"
                "on = cuda\n"
                "run = true\n"
                "[stage slow]\n"
                "timeout = 1\n"
                "run = sleep 30\n");
    HXREQUIRE_EQ_INT(test_sh_(premote, "git commit -qam steps"), 0);
    pnode = test_open_(pdir);
    run = node_queue(pnode, "app", NULL, TRIG_MANUAL, err, sizeof err);
    HXREQUIRE(run > 0);
    HXCHECK_EQ_INT(test_wait_(pnode, run), JOB_ERROR);
    node_close(pnode);

    test_history_(pdir, &jobs);
    HXREQUIRE_EQ_INT(jobs.count, 4);
    HXCHECK_EQ_STR(hx_json_str(test_job_(&jobs, "build", 0), "state"),
                   "failed");
    HXCHECK_EQ_STR(hx_json_str(test_job_(&jobs, "build", 0), "why"),
                   "step 1 (echo one ; false): exit 1");
    HXCHECK_EQ_STR(hx_json_str(test_job_(&jobs, "after", 0), "state"),
                   "skipped");
    HXCHECK_EQ_STR(hx_json_str(test_job_(&jobs, "gpu", 0), "state"), "error");
    HXCHECK_EQ_STR(hx_json_str(test_job_(&jobs, "gpu", 0), "why"),
                   "no agent here has the labels cuda");
    HXCHECK_EQ_STR(hx_json_str(test_job_(&jobs, "slow", 0), "state"),
                   "failed");
    HXCHECK(strncmp(hx_json_str(test_job_(&jobs, "slow", 0), "why"),
                    "timed out after 1 s", 19) == 0);
    HXCHECK(test_read_(pdir, "work/app/src/app/never.txt") == NULL);
    test_history_free_(&jobs);
    free(premote);
    free(pdir);
}

HXTESTS_MAIN()
