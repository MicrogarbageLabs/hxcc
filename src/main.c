/*
 * main.c - hxcc: the command line of one node (design milestone 1).
 *
 *   hxcc [serve]              watch, queue and run until Ctrl+C
 *   hxcc run PROJECT [BRANCH] run a pipeline now and wait: exit 0 passed,
 *                             1 failed, 2 could not run
 *   hxcc check                read the station and every pipeline
 *   hxcc history [N]          the last N jobs
 *
 * The station is found next to the executable (design §4): --dir, else
 * HXCC_DIR, else the folder hxcc was started from when it has an
 * hxcc.station, else the current folder.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "json.h"
#include "node.h"
#include "plat.h"
#include "station.h"
#include "util.h"

static void main_usage_(void)
{
    printf("usage: hxcc [options] [command]\n"
           "\n"
           "commands:\n"
           "  serve               watch the projects' repositories, queue "
           "runs\n"
           "                      and run them until Ctrl+C (the default)\n"
           "  run PROJECT [BRANCH] run a project's pipeline now and wait "
           "for it\n"
           "  check               read the station and each project's "
           "pipeline\n"
           "  history [N]         the last N jobs (default 20)\n"
           "  version, help\n"
           "\n"
           "options:\n"
           "  --dir DIR           where hxcc.station is (default: next to "
           "hxcc,\n"
           "                      else the current folder; or HXCC_DIR)\n"
           "  --instance NAME     the instance under DIR/instances to be "
           "(or\n"
           "                      HXCC_INSTANCE; the only one if there is "
           "one)\n"
           "  -q, --quiet         say only what went wrong\n"
           "\n"
           "exit codes: 0 passed, 1 failed, 2 could not run, 130 "
           "interrupted\n");
}

static int main_instance_fn_(const char *name, int is_dir, void *puser)
{
    char **pfound = (char **)puser;

    if (!is_dir)
        return 1;
    if (*pfound)
    {
        free(*pfound);
        *pfound = hx_strdup("");    /* more than one */
        return 0;
    }
    *pfound = hx_strdup(name);
    return 1;
}

/* The station's folder: see the top of this file. */
static char *main_dir_(const char *given, const char *argv0)
{
    char cwd[4096];
    char *pdir;
    char *pstation;
    const char *penv = getenv("HXCC_DIR");

    if (plat_getcwd(cwd, sizeof cwd) != 0)
        strcpy(cwd, ".");
    if (given)
        return hx_path_abs(cwd, given);
    if (penv && *penv)
        return hx_path_abs(cwd, penv);
    if (strchr(argv0, '/') || strchr(argv0, '\\'))
    {
        pdir = hx_path_parent(argv0);
        pstation = hx_path_join(pdir, "hxcc.station");
        free(pstation);
        pstation = hx_path_join(pdir, "instances");
        if (plat_is_dir(pstation))
        {
            free(pstation);
            pstation = hx_path_join(pdir, "hxcc.station");
        }
        if (plat_is_file(pstation) || plat_is_dir(pstation))
        {
            free(pstation);
            pstation = hx_path_abs(cwd, pdir);
            free(pdir);
            return pstation;
        }
        free(pstation);
        free(pdir);
    }
    return hx_strdup(cwd);
}

static int main_load_(const char *dir, const char *instance, station *pst)
{
    char err[1024];
    char *pinstances;
    char *pfound = NULL;
    int rc;

    if (!instance)
        instance = getenv("HXCC_INSTANCE");
    if (instance && !*instance)
        instance = NULL;
    if (!instance)
    {
        pinstances = hx_path_join(dir, "instances");
        if (plat_is_dir(pinstances))
            plat_list_dir(pinstances, main_instance_fn_, &pfound);
        free(pinstances);
        if (pfound && !*pfound)
        {
            fprintf(stderr, "hxcc: error: %s/instances has several "
                            "instances: name one with --instance\n",
                    dir);
            free(pfound);
            return -1;
        }
        instance = pfound;
    }
    rc = station_load(dir, instance, pst, err, sizeof err);
    free(pfound);
    if (rc != 0)
    {
        fprintf(stderr, "hxcc: error: %s\n", err);
        return -1;
    }
    return 0;
}

/* One hxcc per instance: two would share checkouts and the history. */
static int main_lock_(const char *dir, char **plock)
{
    char *ppath = hx_path_join(dir, "hxcc.pid");
    char *text = hx_read_file(ppath, NULL);
    long pid = text ? atol(text) : 0;
    char mine[32];

    free(text);
    if (pid > 0 && pid != plat_pid() && plat_pid_alive(pid))
    {
        fprintf(stderr, "hxcc: error: hxcc (process %ld) is already running "
                        "in %s\n",
                pid, dir);
        free(ppath);
        return -1;
    }
    snprintf(mine, sizeof mine, "%ld\n", plat_pid());
    hx_write_file(ppath, mine);
    *plock = ppath;
    return 0;
}

static void main_unlock_(char *plock)
{
    if (plock)
        plat_remove(plock);
    free(plock);
}

static int main_check_(node *pnode)
{
    const station *pst = node_station(pnode);
    char err[1024];
    int bad = 0;
    int i;

    printf("station %s: %d slot%s, labels:", pst->name, pst->slots,
           pst->slots == 1 ? "" : "s");
    for (i = 0; i < pst->labels.count; i++)
        printf(" %s", (const char *)pst->labels.items[i]);
    printf("%s\n  folder %s\n", pst->labels.count ? "" : " (none)", pst->dir);
    for (i = 0; i < pst->nprojects; i++)
    {
        if (node_poll(pnode, pst->projects[i].name, 0, err, sizeof err) != 0)
        {
            printf("project %s: %s\n", pst->projects[i].name, err);
            bad = 1;
        }
        else if (node_describe(pnode, pst->projects[i].name) != 0)
            bad = 1;
    }
    return bad ? 2 : 0;
}

static int main_history_(const station *pst, int count)
{
    char *ppath = hx_path_join(pst->dir, "history.jsonl");
    char *text = hx_read_file(ppath, NULL);
    hx_vec lines = { 0 };
    hx_json *pdoc;
    const char *pwhy;
    const char *psus;
    char err[128];
    int i;

    free(ppath);
    if (!text)
    {
        printf("no jobs yet\n");
        return 0;
    }
    hx_split_lines(text, &lines);
    free(text);
    for (i = lines.count > count ? lines.count - count : 0; i < lines.count;
         i++)
    {
        pdoc = hx_json_parse((const char *)lines.items[i], err, sizeof err);
        if (!pdoc)
            continue;
        pwhy = hx_json_str(pdoc, "why");
        psus = hx_json_str(pdoc, "suspects");
        printf("%5d  %-24s %-10s %.7s %-8s %-9s %s%s%s\n",
               (int)hx_json_num(pdoc, "job", 0),
               hx_json_str(pdoc, "project") ? hx_json_str(pdoc, "project")
                                            : "?",
               hx_json_str(pdoc, "branch") ? hx_json_str(pdoc, "branch") : "",
               hx_json_str(pdoc, "rev") ? hx_json_str(pdoc, "rev") : "",
               hx_json_str(pdoc, "trigger") ? hx_json_str(pdoc, "trigger")
                                            : "",
               hx_json_str(pdoc, "state") ? hx_json_str(pdoc, "state") : "",
               pwhy ? pwhy : "", psus ? "; suspects: " : "", psus ? psus : "");
        hx_json_free(pdoc);
    }
    hx_vec_free(&lines);
    return 0;
}

int main(int argc, char **argv)
{
    const char *pdir_arg = NULL;
    const char *pinstance = NULL;
    const char *pcommand = "serve";
    const char *parg1 = NULL;
    const char *parg2 = NULL;
    char err[1024];
    char *pdir;
    char *plock = NULL;
    station st;
    node *pnode;
    int verbose = 1;
    int nargs = 0;
    int run;
    int result;
    int code = 0;
    int i;

    plat_utf8_args(&argc, &argv);
    for (i = 1; i < argc; i++)
    {
        if (strcmp(argv[i], "--dir") == 0 && i + 1 < argc)
            pdir_arg = argv[++i];
        else if (strcmp(argv[i], "--instance") == 0 && i + 1 < argc)
            pinstance = argv[++i];
        else if (strcmp(argv[i], "-q") == 0 ||
                 strcmp(argv[i], "--quiet") == 0)
            verbose = 0;
        else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0)
            pcommand = "help";
        else if (strcmp(argv[i], "--version") == 0)
            pcommand = "version";
        else if (argv[i][0] == '-')
        {
            fprintf(stderr, "hxcc: error: unknown option %s (hxcc help)\n",
                    argv[i]);
            return 2;
        }
        else if (nargs == 0)
            pcommand = argv[i], nargs++;
        else if (nargs == 1)
            parg1 = argv[i], nargs++;
        else if (nargs == 2)
            parg2 = argv[i], nargs++;
        else
        {
            fprintf(stderr, "hxcc: error: too many arguments\n");
            return 2;
        }
    }
    if (strcmp(pcommand, "help") == 0)
    {
        main_usage_();
        return 0;
    }
    if (strcmp(pcommand, "version") == 0)
    {
        printf("hxcc %s\n", HXCC_VERSION);
        return 0;
    }
    if (strcmp(pcommand, "serve") != 0 && strcmp(pcommand, "run") != 0 &&
        strcmp(pcommand, "check") != 0 && strcmp(pcommand, "history") != 0)
    {
        fprintf(stderr, "hxcc: error: unknown command %s (hxcc help)\n",
                pcommand);
        return 2;
    }
    if (strcmp(pcommand, "run") == 0 && !parg1)
    {
        fprintf(stderr, "hxcc: error: run PROJECT [BRANCH]\n");
        return 2;
    }

    pdir = main_dir_(pdir_arg, argv[0]);
    if (main_load_(pdir, pinstance, &st) != 0)
    {
        free(pdir);
        return 2;
    }
    free(pdir);
    if (strcmp(pcommand, "history") == 0)
    {
        code = main_history_(&st, parg1 ? atoi(parg1) : 20);
        station_free(&st);
        return code;
    }
    if (plat_mkdirs(st.dir) != 0 || main_lock_(st.dir, &plock) != 0)
    {
        station_free(&st);
        return 2;
    }
    plat_catch_interrupt();
    if (strcmp(pcommand, "check") == 0)
    {
        pnode = node_open(&st, 0, err, sizeof err);
        if (!pnode)
        {
            fprintf(stderr, "hxcc: error: %s\n", err);
            main_unlock_(plock);
            return 2;
        }
        code = main_check_(pnode);
        node_close(pnode);
        main_unlock_(plock);
        return code;
    }

    pnode = node_open(&st, verbose, err, sizeof err);
    if (!pnode)
    {
        fprintf(stderr, "hxcc: error: %s\n", err);
        main_unlock_(plock);
        return 2;
    }
    if (strcmp(pcommand, "run") == 0)
    {
        run = node_queue(pnode, parg1, parg2, TRIG_MANUAL, err, sizeof err);
        if (run < 0)
        {
            fprintf(stderr, "hxcc: error: %s\n", err);
            code = 2;
        }
        else
        {
            for (;;)
            {
                node_tick(pnode, 0);
                result = node_run_result(pnode, run);
                if (result >= 0)
                {
                    code = result == JOB_PASSED  ? 0
                           : result == JOB_ERROR ? 2
                                                 : 1;
                    break;
                }
                if (plat_interrupted())
                {
                    node_stop(pnode);
                    code = 130;
                    break;
                }
                plat_sleep_ms(50);
            }
        }
    }
    else
    {
        if (verbose)
            printf("hxcc %s: %s is serving %d project%s; Ctrl+C stops\n",
                   HXCC_VERSION, node_station(pnode)->name,
                   node_station(pnode)->nprojects,
                   node_station(pnode)->nprojects == 1 ? "" : "s");
        while (!plat_interrupted())
        {
            node_tick(pnode, 1);
            plat_sleep_ms(200);
        }
        node_stop(pnode);
        code = 130;
    }
    node_close(pnode);
    main_unlock_(plock);
    return code;
}
