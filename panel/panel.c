/* ============================================================
 *  panel.c -- the hxcc command panel, on hxui.
 *
 *  A client of the root (design §9.9, §13): it shows the view and sends
 *  commands, and never changes anything itself.
 *
 *  - Build tree: the root, its relays and agents, with their state and
 *    slots. Approve a machine that asked to enroll, drain one (it
 *    finishes what it has and takes nothing new), resume it, remove it.
 *  - Schedules: commit, nightly and periodic triggers per project; switch
 *    one off, run a project now, add one ("hxql nightly 03:30"), delete.
 *  - Jobs: queued, running with hxci's progress, and finished, with the
 *    suspect when one commit explains a failure. Cancel a live one.
 *  - Log: the selected job's log as it is written.
 *
 *  For now the root is simulated (src/sim.c), and the header says so.
 *
 *  The Nodes page edits an hxcc folder on this machine (src/nfedit.h):
 *  the settings and projects of hxcc.node and of each
 *  nodes/<name>/hxcc.node, one key at a time, keeping the files' spacing and comments. Every change
 *  is checked the way hxcc reads the node files; Save writes the files.
 *
 *    panel [--dir DIR]           the window (DIR: else HXCC_DIR)
 *    panel --shot out.ppm            draw once, save a screenshot, exit
 *    panel --selftest [ppm]          click through a script, check what it did (the
 *                                    Nodes page's part writes selftest-nodes/
 *                                    beside the screenshot, or the panel)
 *
 *  Keys: Ctrl+Q quits. Fonts: DejaVu Sans and Sans Mono (Segoe UI and
 *  Consolas on Windows), or HXCC_FONT and HXCC_MONO.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#include "hxui.h"
#include "client.h"
#include "nfedit.h"
#include "nodeconf.h"
#include "plat.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* ---- colours -------------------------------------------------------------------- */
#define BG      HXU_RGB(20, 22, 28)
#define HEAD    HXU_RGB(28, 31, 40)
#define CARD    HXU_RGB(32, 36, 46)
#define LINE    HXU_RGB(48, 54, 68)
#define TEXT    HXU_RGB(225, 230, 240)
#define DIM     HXU_RGB(140, 148, 165)
#define ACCENT  HXU_RGB(90, 160, 255)
#define GREEN   HXU_RGB(70, 190, 120)
#define RED     HXU_RGB(235, 85, 80)
#define YELLOW  HXU_RGB(230, 180, 60)
#define ORANGE  HXU_RGB(240, 140, 60)
#define GRAY    HXU_RGB(110, 115, 130)
#define ALPHA(c, a) (((c) & 0x00FFFFFFu) | ((hxu_color)(a) << 24))

#define ROW   HXU_DP(30)
#define COLH  HXU_DP(22)             /* a list's column headings */
#define LOGH  HXU_DP(16)

static hxu *ui;
static hxcc_link *link_;
static hxu_font *sans, *mono;
static hxu_evt EV_CLICK;
static int64_t fake_mono = -1;       /* --shot, --selftest: the clock, in steps we choose */
static uint32_t seen_version = ~0u;

static hxu_surface *header, *tree, *sched, *jobs, *logv, *field_s;
static hxu_surface *b_approve, *b_drain, *b_resume, *b_remove;

static hxu_surface *pg_root, *pg_nodes;   /* the pages: one shown at a time */
static int page;                             /* 0 the root, 1 the nodes */
static nfedit nf;                            /* the Nodes page's folder */
static int nf_ok;                            /* one is open */
static hxu_rect tab_r[2];

static int sel_node = -1, sel_job = -1;
static int scroll_tree, scroll_sched, scroll_jobs;
static int hover_tree = -1, hover_sched = -1, hover_jobs = -1;

static char toast[128];
static int toast_bad;
static int64_t toast_until;

enum { B_APPROVE = 1, B_DRAIN, B_RESUME, B_REMOVE, B_ADD, B_PADD, B_PREMOVE, B_REVERT, B_SAVE };

static hxcc_view *V(void) { return &link_->view; }
static int64_t mono_ms(void) { return fake_mono >= 0 ? fake_mono : (int64_t)(hxu_time_us(ui) / 1000); }

/* ---- text ----------------------------------------------------------------------- */
static hxu_unit text_w(hxu_font *f, hxu_unit size, const char *s, int n) {
    return f ? hxu_text_measure(f, size, s, n).width : 0;
}

/* the baseline that centres a line of f in a box h tall starting at y */
static hxu_unit mid(hxu_font *f, hxu_unit size, hxu_unit y, hxu_unit h) {
    if (!f) return y + h / 2;
    hxu_text_metrics m = hxu_text_measure(f, size, "Ag", 2);
    return y + (h + m.ascent - m.descent) / 2;
}

/* draw s at (x, base), cut short with an ellipsis to fit maxw (0: no limit); returns the width */
static hxu_unit text(hxu_canvas *c, hxu_font *f, hxu_unit size, hxu_unit x, hxu_unit base, const char *s,
                     hxu_unit maxw, hxu_color col) {
    if (!f || !s) return 0;
    int n = (int)strlen(s);
    if (maxw > 0 && text_w(f, size, s, n) > maxw) {
        hxu_unit dots = text_w(f, size, "\xe2\x80\xa6", -1);
        while (n > 0 && text_w(f, size, s, n) + dots > maxw) {
            do n--; while (n > 0 && (s[n] & 0xC0) == 0x80);
        }
        hxu_unit w = hxu_draw_text(c, f, size, x, base, s, n, col);
        return w + hxu_draw_text(c, f, size, x + w, base, "\xe2\x80\xa6", -1, col);
    }
    return hxu_draw_text(c, f, size, x, base, s, n, col);
}

static void text_right(hxu_canvas *c, hxu_font *f, hxu_unit size, hxu_unit right, hxu_unit base, const char *s,
                       hxu_color col) {
    text(c, f, size, right - text_w(f, size, s, -1), base, s, 0, col);
}

/* a tinted pill with its label in the same colour */
static void chip(hxu_canvas *c, hxu_rect r, const char *label, hxu_color col) {
    hxu_fill(c, r, r.h / 2, ALPHA(col, 48));
    if (sans) {
        hxu_unit w = text_w(sans, HXU_DP(11), label, -1);
        text(c, sans, HXU_DP(11), r.x + (r.w - w) / 2, mid(sans, HXU_DP(11), r.y, r.h), label, 0, col);
    }
}

/* a small button drawn inside a list row */
static void pill_button(hxu_canvas *c, hxu_rect r, const char *label, hxu_color col, int hot) {
    hxu_fill(c, r, HXU_DP(5), hot ? ALPHA(col, 90) : ALPHA(col, 40));
    hxu_stroke(c, r, HXU_DP(5), HXU_DP(1), ALPHA(col, hot ? 220 : 120));
    if (sans) {
        hxu_unit w = text_w(sans, HXU_DP(12), label, -1);
        text(c, sans, HXU_DP(12), r.x + (r.w - w) / 2, mid(sans, HXU_DP(12), r.y, r.h), label, 0, TEXT);
    }
}

static int in(hxu_rect r, hxu_unit x, hxu_unit y) { return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h; }

static void say(int bad, const char *fmt, const char *arg) {
    snprintf(toast, sizeof toast, fmt, arg ? arg : "");
    toast_bad = bad;
    toast_until = mono_ms() + 6000;
    hxu_invalidate(header);
}

static int send(int kind, int id, int arg, const char *text_, const char *ok) {
    hxcc_cmd cmd = { .kind = kind, .id = id, .arg = arg };
    char err[96];
    if (text_) snprintf(cmd.text, sizeof cmd.text, "%s", text_);
    if (link_->send(link_, &cmd, err, sizeof err)) { say(1, "%s", err); return -1; }
    if (ok) say(0, "%s", ok);
    return 0;
}

/* "3m 12s", "1h 04m", "2d 3h" */
static void span(char *out, size_t n, int64_t ms) {
    long s = (long)(ms / 1000);
    if (s < 0) s = 0;
    if (s < 3600) snprintf(out, n, "%ldm %02lds", s / 60, s % 60);
    else if (s < 86400) snprintf(out, n, "%ldh %02ldm", s / 3600, s / 60 % 60);
    else snprintf(out, n, "%ldd %ldh", s / 86400, s / 3600 % 24);
}

/* ---- lookups -------------------------------------------------------------------- */
static hxcc_node *node_by_id(int id) {
    for (int i = 0; i < V()->nnodes; i++) if (V()->nodes[i].id == id) return &V()->nodes[i];
    return NULL;
}

static hxcc_job *job_by_id(int id) {
    for (int i = 0; i < V()->njobs; i++) if (V()->jobs[i].id == id) return &V()->jobs[i];
    return NULL;
}

/* the tree in display order: depth first from the root */
static int tree_n, tree_ix[HXCC_MAX_NODES], tree_depth[HXCC_MAX_NODES];
static void tree_walk(int id, int depth) {
    for (int i = 0; i < V()->nnodes && tree_n < HXCC_MAX_NODES; i++)
        if (V()->nodes[i].parent == id) {
            tree_ix[tree_n] = i;
            tree_depth[tree_n++] = depth;
            tree_walk(V()->nodes[i].id, depth + 1);
        }
}
static void tree_order(void) { tree_n = 0; tree_walk(-1, 0); }

/* jobs in display order: running, then queued in the order they'll run, then finished, newest first */
static int jobs_n, jobs_ix[HXCC_MAX_JOBS];
static int job_rank(const hxcc_job *j) { return j->state == HXCC_JOB_RUNNING ? 0 : j->state == HXCC_JOB_QUEUED ? 1 : 2; }
static int job_cmp(const void *a, const void *b) {
    const hxcc_job *x = &V()->jobs[*(const int *)a], *y = &V()->jobs[*(const int *)b];
    if (job_rank(x) != job_rank(y)) return job_rank(x) - job_rank(y);
    if (job_rank(x) == 1 && x->trigger != y->trigger) return x->trigger - y->trigger;
    if (job_rank(x) == 1) return x->id - y->id;
    return y->id - x->id;
}
static void jobs_order(void) {
    jobs_n = V()->njobs;
    for (int i = 0; i < jobs_n; i++) jobs_ix[i] = i;
    qsort(jobs_ix, (size_t)jobs_n, sizeof jobs_ix[0], job_cmp);
}

/* A project is broken while the newest result of any of its stages is a
 * failure: 1 broken, 0 green, -1 no results yet. */
static int project_broken(const char *project) {
    const hxcc_job *newest[8];
    int n = 0;
    for (int i = 0; i < V()->njobs; i++) {
        const hxcc_job *j = &V()->jobs[i];
        if (strcmp(j->project, project) || (j->state != HXCC_JOB_PASSED && j->state != HXCC_JOB_FAILED)) continue;
        int k = 0;
        while (k < n && strcmp(newest[k]->stage, j->stage)) k++;
        if (k == n && n < 8) newest[n++] = j;
        else if (k < n && j->ended > newest[k]->ended) newest[k] = j;
    }
    int broken = n ? 0 : -1;
    for (int k = 0; k < n; k++) broken |= newest[k]->state == HXCC_JOB_FAILED;
    return broken;
}

static hxu_color job_color(int state) {
    switch (state) {
    case HXCC_JOB_QUEUED: return GRAY;
    case HXCC_JOB_RUNNING: return ACCENT;
    case HXCC_JOB_PASSED: return GREEN;
    case HXCC_JOB_FAILED: return RED;
    default: return DIM;
    }
}

/* ---- scrolling lists ------------------------------------------------------------ */
static int rows_visible(hxu_surface *s, hxu_unit top) { return (int)((hxu_bounds(s).h - top) / ROW); }

static void clamp_scroll(int *sc, int rows, int visible) {
    int max = rows - visible;
    if (*sc > max) *sc = max;
    if (*sc < 0) *sc = 0;
}

/* the row under y, or -1 */
static int row_at(hxu_unit y, hxu_unit top, int scroll, int rows) {
    if (y < top) return -1;
    int r = (int)((y - top) / ROW) + scroll;
    return r < rows ? r : -1;
}

static hxu_unit row_y(int row, hxu_unit top, int scroll) { return top + (hxu_unit)(row - scroll) * ROW; }

static void draw_row_bg(hxu_canvas *c, hxu_unit w, hxu_unit y, int selected, int hovered) {
    if (selected) hxu_fill(c, (hxu_rect){ HXU_DP(4), y + HXU_DP(2), w - HXU_DP(8), ROW - HXU_DP(4) }, HXU_DP(6), ALPHA(ACCENT, 46));
    else if (hovered) hxu_fill(c, (hxu_rect){ HXU_DP(4), y + HXU_DP(2), w - HXU_DP(8), ROW - HXU_DP(4) }, HXU_DP(6), ALPHA(0xFFFFFF, 12));
}

/* a thin bar at the right edge when there are more rows than fit */
static void scrollbar(hxu_canvas *c, hxu_rect b, hxu_unit top, int scroll, int rows, int visible) {
    if (rows <= visible || visible <= 0) return;
    hxu_unit h = b.h - top, bh = (hxu_unit)((int64_t)h * visible / rows);
    hxu_unit y = top + (hxu_unit)((int64_t)h * scroll / rows);
    hxu_fill(c, (hxu_rect){ b.w - HXU_DP(4), y, HXU_DP(3), bh }, HXU_DP(1), ALPHA(0xFFFFFF, 60));
}

static void column_heads(hxu_canvas *c, const hxu_unit *x, const char **names, int n) {
    for (int i = 0; i < n; i++)
        text(c, sans, HXU_DP(11), x[i], mid(sans, HXU_DP(11), 0, COLH), names[i], 0, DIM);
}

static int wheel(int *scroll, hxu_event *e, int rows, int visible) {
    hxu_pointer *p = e->data;
    *scroll += p->wheel_y > 0 ? 2 : p->wheel_y < 0 ? -2 : 0;
    clamp_scroll(scroll, rows, visible);
    hxu_invalidate(e->target);
    return 1;
}

/* ---- the build tree ------------------------------------------------------------- */
static void refresh_actions(void);

static void draw_tree(hxu_surface *s, hxu_canvas *c) {
    hxu_rect b = hxu_bounds(s);
    tree_order();
    clamp_scroll(&scroll_tree, tree_n, rows_visible(s, 0));
    scrollbar(c, b, 0, scroll_tree, tree_n, rows_visible(s, 0));
    for (int r = scroll_tree; r < tree_n; r++) {
        hxu_unit y = row_y(r, 0, scroll_tree);
        if (y + ROW > b.h) break;                    /* whole rows only: a list draws in its own bounds */
        const hxcc_node *n = &V()->nodes[tree_ix[r]];
        draw_row_bg(c, b.w, y, n->id == sel_node, r == hover_tree);
        hxu_unit x = HXU_DP(14) + (hxu_unit)tree_depth[r] * HXU_DP(18);
        if (tree_depth[r] > 0) {                     /* the branch to the parent */
            hxu_unit px = x - HXU_DP(12);
            hxu_fill(c, (hxu_rect){ px, y - HXU_DP(4), HXU_DP(1), ROW / 2 + HXU_DP(4) }, 0, LINE);
            hxu_fill(c, (hxu_rect){ px, y + ROW / 2, HXU_DP(8), HXU_DP(1) }, 0, LINE);
        }
        hxu_color dot = n->state == HXCC_NODE_ONLINE ? (n->busy ? ACCENT : GREEN)
                      : n->state == HXCC_NODE_DRAINING ? YELLOW : n->state == HXCC_NODE_PENDING ? ORANGE : GRAY;
        hxu_rect d = { x, y + ROW / 2 - HXU_DP(4), HXU_DP(8), HXU_DP(8) };
        if (n->state == HXCC_NODE_PENDING) hxu_stroke_ellipse(c, d, HXU_DP(2), dot);
        else hxu_fill_ellipse(c, d, dot);
        x += HXU_DP(16);
        hxu_unit base = mid(sans, HXU_DP(13), y, ROW);
        hxu_color namec = n->state == HXCC_NODE_OFFLINE ? DIM : TEXT;
        x += text(c, sans, HXU_DP(13), x, base, n->name, HXU_DP(110), namec) + HXU_DP(8);

        /* the right-hand side: slots, or the state when it can't run anything */
        hxu_unit right = b.w - HXU_DP(12);
        char tmp[32];
        if (n->role != HXCC_AGENT) {
            int busy = 0, slots = 0;
            for (int i = 0; i < V()->nnodes; i++) {   /* everything under it */
                const hxcc_node *m = &V()->nodes[i];
                for (const hxcc_node *p = m; p; p = node_by_id(p->parent))
                    if (p->parent == n->id) { if (m->role == HXCC_AGENT && (m->state == HXCC_NODE_ONLINE || m->state == HXCC_NODE_DRAINING)) { busy += m->busy; slots += m->slots; } break; }
            }
            snprintf(tmp, sizeof tmp, "%s  %d/%d", n->role == HXCC_ROOT ? "root" : "relay", busy, slots);
            text_right(c, sans, HXU_DP(11), right, mid(sans, HXU_DP(11), y, ROW), tmp, DIM);
            right -= text_w(sans, HXU_DP(11), tmp, -1);
        } else if (n->state == HXCC_NODE_PENDING) {
            chip(c, (hxu_rect){ right - HXU_DP(96), y + HXU_DP(7), HXU_DP(96), ROW - HXU_DP(14) }, "wants to join", ORANGE);
            right -= HXU_DP(96);
        } else if (n->state == HXCC_NODE_OFFLINE) {
            text_right(c, sans, HXU_DP(11), right, mid(sans, HXU_DP(11), y, ROW), "offline", DIM);
            right -= text_w(sans, HXU_DP(11), "offline", -1);
        } else {
            for (int k = 0; k < n->slots; k++) {      /* a box a slot, filled while busy */
                hxu_rect sl = { right - (hxu_unit)(n->slots - k) * HXU_DP(11), y + ROW / 2 - HXU_DP(6), HXU_DP(8), HXU_DP(12) };
                if (k < n->busy) hxu_fill(c, sl, HXU_DP(2), ACCENT);
                else hxu_stroke(c, sl, HXU_DP(2), HXU_DP(1), GRAY);
            }
            right -= (hxu_unit)n->slots * HXU_DP(11);
            if (n->state == HXCC_NODE_DRAINING) {
                chip(c, (hxu_rect){ right - HXU_DP(60), y + HXU_DP(7), HXU_DP(54), ROW - HXU_DP(14) },
                     n->busy ? "draining" : "drained", YELLOW);
                right -= HXU_DP(60);
            }
        }
        if (n->role == HXCC_AGENT && right - x > HXU_DP(24))
            text(c, sans, HXU_DP(11), x, mid(sans, HXU_DP(11), y, ROW), n->labels, right - x - HXU_DP(8), DIM);
    }
}

static int on_tree(hxu_surface *s, hxu_event *e) {
    if (e->phase != HXU_PHASE_TARGET) return 0;
    hxu_pointer *p = e->data;
    switch (e->type) {
    case HXU_EV_WHEEL: tree_order(); return wheel(&scroll_tree, e, tree_n, rows_visible(s, 0));
    case HXU_EV_POINTER_MOVE: case HXU_EV_LEAVE: {
        tree_order();
        int r = e->type == HXU_EV_LEAVE ? -1 : row_at(p->y, 0, scroll_tree, tree_n);
        if (r != hover_tree) { hover_tree = r; hxu_invalidate(s); }
        return 0;
    }
    case HXU_EV_POINTER_DOWN: {
        tree_order();
        int r = row_at(p->y, 0, scroll_tree, tree_n);
        sel_node = r >= 0 ? V()->nodes[tree_ix[r]].id : -1;
        refresh_actions();
        hxu_invalidate(s);
        return 1;
    }
    }
    return 0;
}

/* ---- schedules ------------------------------------------------------------------ */
/* the columns, from the left; the run and delete buttons sit at the right */
static void sched_cols(hxu_unit *x) {
    x[0] = HXU_DP(12); x[1] = HXU_DP(60); x[2] = HXU_DP(190); x[3] = HXU_DP(320); x[4] = HXU_DP(470);
}
static hxu_rect sched_toggle(hxu_unit y) { return (hxu_rect){ HXU_DP(12), y + HXU_DP(6), HXU_DP(34), HXU_DP(18) }; }
static hxu_rect sched_run(hxu_unit w, hxu_unit y) { return (hxu_rect){ w - HXU_DP(130), y + HXU_DP(4), HXU_DP(80), HXU_DP(22) }; }
static hxu_rect sched_del(hxu_unit w, hxu_unit y) { return (hxu_rect){ w - HXU_DP(42), y + HXU_DP(4), HXU_DP(30), HXU_DP(22) }; }

static void sched_what(const hxcc_schedule *c, char *out, size_t n) {
    if (c->kind == HXCC_SCHED_COMMIT) snprintf(out, n, "commit %s", c->text);
    else if (c->kind == HXCC_SCHED_NIGHTLY) snprintf(out, n, "nightly %02d:%02d", c->arg / 60, c->arg % 60);
    else if (c->arg % 60) snprintf(out, n, "every %dm", c->arg);
    else snprintf(out, n, "every %dh", c->arg / 60);
}

static void draw_sched(hxu_surface *s, hxu_canvas *c) {
    hxu_rect b = hxu_bounds(s);
    hxu_unit x[5];
    static const char *heads[5] = { "ON", "PROJECT", "TRIGGER", "NEXT RUN", "LAST" };
    sched_cols(x);
    column_heads(c, x, heads, 5);
    hxu_fill(c, (hxu_rect){ 0, COLH - HXU_DP(1), b.w, HXU_DP(1) }, 0, LINE);
    clamp_scroll(&scroll_sched, V()->nsched, rows_visible(s, COLH));
    scrollbar(c, b, COLH, scroll_sched, V()->nsched, rows_visible(s, COLH));
    for (int r = scroll_sched; r < V()->nsched; r++) {
        hxu_unit y = row_y(r, COLH, scroll_sched);
        if (y + ROW > b.h) break;                    /* whole rows only: a list draws in its own bounds */
        const hxcc_schedule *sc = &V()->sched[r];
        draw_row_bg(c, b.w, y, 0, r == hover_sched);
        hxu_rect t = sched_toggle(y);                /* a switch */
        hxu_fill(c, t, t.h / 2, sc->enabled ? GREEN : ALPHA(GRAY, 120));
        hxu_fill_ellipse(c, (hxu_rect){ sc->enabled ? t.x + t.w - t.h + HXU_DP(2) : t.x + HXU_DP(2), t.y + HXU_DP(2),
                                        t.h - HXU_DP(4), t.h - HXU_DP(4) }, TEXT);
        hxu_unit base = mid(sans, HXU_DP(13), y, ROW);
        hxu_color tc = sc->enabled ? TEXT : DIM;
        char tmp[48];
        text(c, sans, HXU_DP(13), x[1], base, sc->project, x[2] - x[1] - HXU_DP(8), tc);
        sched_what(sc, tmp, sizeof tmp);
        text(c, sans, HXU_DP(13), x[2], base, tmp, x[3] - x[2] - HXU_DP(8), tc);
        if (!sc->enabled) snprintf(tmp, sizeof tmp, "off");
        else if (sc->kind == HXCC_SCHED_COMMIT) snprintf(tmp, sizeof tmp, "on each commit");
        else { char d[24]; span(d, sizeof d, sc->next - V()->now); snprintf(tmp, sizeof tmp, "in %s", d); }
        text(c, sans, HXU_DP(13), x[3], base, tmp, x[4] - x[3] - HXU_DP(8), DIM);
        int broken = project_broken(sc->project);
        if (broken >= 0) chip(c, (hxu_rect){ x[4], y + HXU_DP(7), HXU_DP(60), ROW - HXU_DP(14) },
                              broken ? "broken" : "green", broken ? RED : GREEN);
        int hot = r == hover_sched;
        pill_button(c, sched_run(b.w, y), "Run now", ACCENT, hot);
        pill_button(c, sched_del(b.w, y), "\xc3\x97", RED, hot);
    }
}

static int on_sched(hxu_surface *s, hxu_event *e) {
    if (e->phase != HXU_PHASE_TARGET) return 0;
    hxu_pointer *p = e->data;
    int n = V()->nsched;
    switch (e->type) {
    case HXU_EV_WHEEL: return wheel(&scroll_sched, e, n, rows_visible(s, COLH));
    case HXU_EV_POINTER_MOVE: case HXU_EV_LEAVE: {
        int r = e->type == HXU_EV_LEAVE ? -1 : row_at(p->y, COLH, scroll_sched, n);
        if (r != hover_sched) { hover_sched = r; hxu_invalidate(s); }
        return 0;
    }
    case HXU_EV_POINTER_DOWN: {
        int r = row_at(p->y, COLH, scroll_sched, n);
        if (r < 0) return 1;
        hxcc_schedule sc = V()->sched[r];            /* a copy: the command may move the array */
        hxu_unit y = row_y(r, COLH, scroll_sched), w = hxu_bounds(s).w;
        char msg[96];
        if (in(sched_toggle(y), p->x, p->y)) {
            snprintf(msg, sizeof msg, "%s %s", sc.project, sc.enabled ? "schedule off" : "schedule on");
            send(HXCC_CMD_SCHED_ENABLE, sc.id, !sc.enabled, NULL, msg);
        } else if (in(sched_run(w, y), p->x, p->y)) {
            snprintf(msg, sizeof msg, "%s queued to run now", sc.project);
            send(HXCC_CMD_RUN, 0, 0, sc.project, msg);
        } else if (in(sched_del(w, y), p->x, p->y)) {
            char what[48];
            sched_what(&sc, what, sizeof what);
            snprintf(msg, sizeof msg, "deleted %s %s", sc.project, what);
            send(HXCC_CMD_SCHED_DELETE, sc.id, 0, NULL, msg);
        }
        hxu_invalidate(s);
        return 1;
    }
    }
    return 0;
}

/* ---- jobs ----------------------------------------------------------------------- */
static void jobs_cols(hxu_unit *x) {
    x[0] = HXU_DP(12); x[1] = HXU_DP(96); x[2] = HXU_DP(140); x[3] = HXU_DP(290);
    x[4] = HXU_DP(364); x[5] = HXU_DP(494); x[6] = HXU_DP(586);
}
static hxu_rect jobs_cancel(hxu_unit w, hxu_unit y) { return (hxu_rect){ w - HXU_DP(80), y + HXU_DP(4), HXU_DP(68), HXU_DP(22) }; }

static void draw_jobs(hxu_surface *s, hxu_canvas *c) {
    hxu_rect b = hxu_bounds(s);
    hxu_unit x[7];
    static const char *heads[7] = { "STATE", "JOB", "PROJECT / STAGE", "TRIGGER", "COMMIT", "AGENT", "PROGRESS" };
    jobs_cols(x);
    column_heads(c, x, heads, 7);
    hxu_fill(c, (hxu_rect){ 0, COLH - HXU_DP(1), b.w, HXU_DP(1) }, 0, LINE);
    jobs_order();
    clamp_scroll(&scroll_jobs, jobs_n, rows_visible(s, COLH));
    scrollbar(c, b, COLH, scroll_jobs, jobs_n, rows_visible(s, COLH));
    for (int r = scroll_jobs; r < jobs_n; r++) {
        hxu_unit y = row_y(r, COLH, scroll_jobs);
        if (y + ROW > b.h) break;                    /* whole rows only: a list draws in its own bounds */
        const hxcc_job *j = &V()->jobs[jobs_ix[r]];
        draw_row_bg(c, b.w, y, j->id == sel_job, r == hover_jobs);
        hxu_color col = job_color(j->state);
        chip(c, (hxu_rect){ x[0], y + HXU_DP(7), HXU_DP(74), ROW - HXU_DP(14) }, hxcc_job_state_name(j->state), col);
        hxu_unit base = mid(sans, HXU_DP(13), y, ROW);
        char tmp[96];
        snprintf(tmp, sizeof tmp, "#%d", j->id);
        text(c, sans, HXU_DP(12), x[1], base, tmp, 0, DIM);
        snprintf(tmp, sizeof tmp, "%s / %s", j->project, j->stage);
        text(c, sans, HXU_DP(13), x[2], base, tmp, x[3] - x[2] - HXU_DP(8), TEXT);
        text(c, sans, HXU_DP(12), x[3], base, hxcc_trigger_name(j->trigger), 0, DIM);
        snprintf(tmp, sizeof tmp, "%s %s", j->rev, j->author);
        text(c, sans, HXU_DP(12), x[4], base, tmp, x[5] - x[4] - HXU_DP(8), DIM);
        const hxcc_node *n = node_by_id(j->node);
        text(c, sans, HXU_DP(12), x[5], base, n ? n->name : j->node >= 0 ? "(removed)" : "\xe2\x80\x94", x[6] - x[5] - HXU_DP(8), DIM);

        int live = j->state <= HXCC_JOB_RUNNING;
        hxu_unit right = live ? b.w - HXU_DP(90) : b.w - HXU_DP(12), pw = right - x[6];
        char d[24];
        if (j->state == HXCC_JOB_RUNNING) {          /* hxci's progress: a bar, failures in red */
            hxu_unit bw = pw - HXU_DP(70);
            if (bw > HXU_DP(20)) {
                hxu_rect bar = { x[6], y + ROW / 2 - HXU_DP(3), bw, HXU_DP(6) };
                hxu_fill(c, bar, HXU_DP(3), ALPHA(GRAY, 90));
                hxu_fill(c, (hxu_rect){ bar.x, bar.y, (hxu_unit)((int64_t)bw * j->done / (j->tests ? j->tests : 1)), bar.h },
                         HXU_DP(3), j->failed ? RED : ACCENT);
            }
            if (j->done) snprintf(tmp, sizeof tmp, "%d/%d%s", j->done, j->tests, j->failed ? " !" : "");
            else snprintf(tmp, sizeof tmp, "building");
            text_right(c, sans, HXU_DP(11), right, mid(sans, HXU_DP(11), y, ROW), tmp, j->failed ? RED : DIM);
        } else if (j->state == HXCC_JOB_QUEUED) {
            span(d, sizeof d, V()->now - j->queued);
            snprintf(tmp, sizeof tmp, "waiting %s", d);
            text(c, sans, HXU_DP(12), x[6], base, tmp, pw, DIM);
        } else {
            span(d, sizeof d, j->ended - (j->started ? j->started : j->queued));
            if (j->state == HXCC_JOB_FAILED && j->suspect[0])
                snprintf(tmp, sizeof tmp, "%d failed \xc2\xb7 suspect %s", j->failed, j->suspect);
            else if (j->state == HXCC_JOB_FAILED) snprintf(tmp, sizeof tmp, "%d failed \xc2\xb7 %s", j->failed, d);
            else if (j->state == HXCC_JOB_PASSED && j->flaky) snprintf(tmp, sizeof tmp, "%d tests, %d flaky \xc2\xb7 %s", j->tests, j->flaky, d);
            else if (j->state == HXCC_JOB_PASSED) snprintf(tmp, sizeof tmp, "%d tests \xc2\xb7 %s", j->tests, d);
            else snprintf(tmp, sizeof tmp, "cancelled");
            text(c, sans, HXU_DP(12), x[6], base, tmp, pw, j->state == HXCC_JOB_FAILED ? RED : DIM);
        }
        if (live) pill_button(c, jobs_cancel(b.w, y), "Cancel", RED, r == hover_jobs);
    }
    if (!jobs_n) text(c, sans, HXU_DP(13), x[0], COLH + HXU_DP(24), "No jobs yet.", 0, DIM);
}

static int on_jobs(hxu_surface *s, hxu_event *e) {
    if (e->phase != HXU_PHASE_TARGET) return 0;
    hxu_pointer *p = e->data;
    jobs_order();
    switch (e->type) {
    case HXU_EV_WHEEL: return wheel(&scroll_jobs, e, jobs_n, rows_visible(s, COLH));
    case HXU_EV_POINTER_MOVE: case HXU_EV_LEAVE: {
        int r = e->type == HXU_EV_LEAVE ? -1 : row_at(p->y, COLH, scroll_jobs, jobs_n);
        if (r != hover_jobs) { hover_jobs = r; hxu_invalidate(s); }
        return 0;
    }
    case HXU_EV_POINTER_DOWN: {
        int r = row_at(p->y, COLH, scroll_jobs, jobs_n);
        if (r < 0) return 1;
        const hxcc_job *j = &V()->jobs[jobs_ix[r]];
        int id = j->id;
        if (j->state <= HXCC_JOB_RUNNING && in(jobs_cancel(hxu_bounds(s).w, row_y(r, COLH, scroll_jobs)), p->x, p->y)) {
            char msg[64];
            snprintf(msg, sizeof msg, "#%d cancelled", id);
            send(HXCC_CMD_CANCEL, id, 0, NULL, msg);
        }
        sel_job = id;
        hxu_invalidate(s);
        hxu_invalidate(logv);
        return 1;
    }
    }
    return 0;
}

/* ---- the log -------------------------------------------------------------------- */
static void draw_log(hxu_surface *s, hxu_canvas *c) {
    hxu_rect b = hxu_bounds(s);
    const char *lines[64];
    const hxcc_job *j = job_by_id(sel_job);
    if (!j) { text(c, sans, HXU_DP(13), HXU_DP(12), HXU_DP(20), "Pick a job to see its log.", 0, DIM); return; }
    int fit = (int)(b.h / LOGH);
    if (fit > 64) fit = 64;
    int n = link_->log(link_, sel_job, lines, fit);
    hxu_font *f = mono ? mono : sans;
    for (int i = 0; i < n; i++) {
        const char *l = lines[i];
        hxu_color col = !strncmp(l, "FAIL", 4) || !strncmp(l, "blame: one", 10) ? RED
                      : !strncmp(l, "RETRY", 5) ? ORANGE : !strncmp(l, "hxci", 4) ? ACCENT
                      : !strncmp(l, "lease lost", 10) || !strncmp(l, "cancelled", 9) ? YELLOW : DIM;
        text(c, f, HXU_DP(12), HXU_DP(12), (hxu_unit)(i + 1) * LOGH - HXU_DP(3), l, b.w - HXU_DP(24), col);
    }
}

/* ---- cards and the header --------------------------------------------------------- */
static void card(hxu_canvas *c, hxu_surface *s, const char *title, const char *note) {
    hxu_rect b = hxu_bounds(s);
    hxu_fill(c, b, HXU_DP(10), CARD);
    hxu_unit w = text(c, sans, HXU_DP(15), HXU_DP(16), HXU_DP(26), title, 0, TEXT);
    if (note) text(c, sans, HXU_DP(12), HXU_DP(16) + w + HXU_DP(12), HXU_DP(26), note, b.w - w - HXU_DP(40), DIM);
}

static void draw_tree_card(hxu_surface *s, hxu_canvas *c) {
    int on = 0, agents = 0, pend = 0;
    for (int i = 0; i < V()->nnodes; i++) {
        const hxcc_node *n = &V()->nodes[i];
        if (n->role != HXCC_AGENT) continue;
        if (n->state == HXCC_NODE_PENDING) { pend++; continue; }
        agents++;
        if (n->state == HXCC_NODE_ONLINE) on++;
    }
    char note[64];
    snprintf(note, sizeof note, pend ? "%d of %d agents taking jobs \xc2\xb7 %d to approve" : "%d of %d agents taking jobs",
             on, agents, pend);
    card(c, s, "Build tree", note);
}

static void draw_sched_card(hxu_surface *s, hxu_canvas *c) {
    int on = 0;
    for (int i = 0; i < V()->nsched; i++) on += V()->sched[i].enabled;
    char note[48];
    snprintf(note, sizeof note, "%d of %d on", on, V()->nsched);
    card(c, s, "Schedules", note);
}

static void draw_jobs_card(hxu_surface *s, hxu_canvas *c) {
    int run = 0, q = 0;
    for (int i = 0; i < V()->njobs; i++) { run += V()->jobs[i].state == HXCC_JOB_RUNNING; q += V()->jobs[i].state == HXCC_JOB_QUEUED; }
    char note[48];
    snprintf(note, sizeof note, "%d running \xc2\xb7 %d queued", run, q);
    card(c, s, "Jobs", note);
}

static void draw_log_card(hxu_surface *s, hxu_canvas *c) {
    const hxcc_job *j = job_by_id(sel_job);
    char note[96] = "";
    if (j) {
        const hxcc_node *n = node_by_id(j->node);
        snprintf(note, sizeof note, "#%d %s / %s%s%s", j->id, j->project, j->stage, n ? " on " : "", n ? n->name : "");
    }
    card(c, s, "Log", j ? note : NULL);
}

static void draw_header(hxu_surface *s, hxu_canvas *c) {
    hxu_rect b = hxu_bounds(s);
    hxu_fill(c, b, 0, HEAD);
    hxu_fill(c, (hxu_rect){ 0, b.h - HXU_DP(1), b.w, HXU_DP(1) }, 0, LINE);
    hxu_unit base = mid(sans, HXU_DP(16), 0, b.h), x = HXU_DP(16);
    hxu_fill_ellipse(c, (hxu_rect){ x, b.h / 2 - HXU_DP(6), HXU_DP(12), HXU_DP(12) }, V()->up ? GREEN : RED);
    x += HXU_DP(22);
    x += text(c, sans, HXU_DP(16), x, base, "hxcc", 0, TEXT) + HXU_DP(8);
    x += text(c, sans, HXU_DP(14), x, base, "command panel", 0, DIM) + HXU_DP(20);
    static const char *tabs[2] = { "Root", "Nodes" };
    for (int i = 0; i < 2; i++) {                    /* the pages */
        hxu_unit w = text_w(sans, HXU_DP(13), tabs[i], -1) + HXU_DP(24);
        tab_r[i] = (hxu_rect){ x, b.h / 2 - HXU_DP(13), w, HXU_DP(26) };
        if (i == page) hxu_fill(c, tab_r[i], HXU_DP(6), ALPHA(ACCENT, 70));
        else hxu_stroke(c, tab_r[i], HXU_DP(6), HXU_DP(1), LINE);
        text(c, sans, HXU_DP(13), x + HXU_DP(12), mid(sans, HXU_DP(13), tab_r[i].y, tab_r[i].h), tabs[i], 0,
             i == page ? TEXT : DIM);
        x += w + HXU_DP(6);
    }
    x += HXU_DP(14);
    char tmp[300];
    if (page == 0) {
        snprintf(tmp, sizeof tmp, "root %s", V()->root);
        x += text(c, sans, HXU_DP(13), x, base, tmp, 0, TEXT) + HXU_DP(10);
        hxu_unit cw = text_w(sans, HXU_DP(11), V()->link, -1) + HXU_DP(20);
        chip(c, (hxu_rect){ x, b.h / 2 - HXU_DP(10), cw, HXU_DP(20) }, V()->link,
             strcmp(V()->link, "simulated") ? GREEN : YELLOW);
        x += cw + HXU_DP(20);
    } else {
        snprintf(tmp, sizeof tmp, "%s", nf_ok ? nf.dir : "no hxcc folder");
        x += text(c, sans, HXU_DP(13), x, base, tmp, HXU_DP(360), nf_ok ? TEXT : DIM) + HXU_DP(20);
    }

    time_t t = (time_t)(V()->now / 1000);
    struct tm *g = gmtime(&t);
    char clock[40] = "";
    if (g) strftime(clock, sizeof clock, "%Y-%m-%d %H:%M:%S UTC", g);
    hxu_unit cr = b.w - HXU_DP(16);
    text_right(c, sans, HXU_DP(13), cr, base, clock, DIM);
    cr -= text_w(sans, HXU_DP(13), clock, -1) + HXU_DP(24);

    int broken = 0;                                  /* projects whose newest result is a failure */
    for (int i = 0; i < V()->nsched; i++) {
        int dup = 0;
        for (int k = 0; k < i; k++) dup |= !strcmp(V()->sched[k].project, V()->sched[i].project);
        broken += !dup && project_broken(V()->sched[i].project) == 1;
    }
    if (toast[0] && mono_ms() < toast_until) {
        text(c, sans, HXU_DP(13), x, base, toast, cr - x, toast_bad ? RED : GREEN);
    } else if (page == 1) {
        if (nf_ok && nfedit_dirty(&nf, -1)) text(c, sans, HXU_DP(13), x, base, "unsaved changes", cr - x, YELLOW);
    } else {
        snprintf(tmp, sizeof tmp, broken == 1 ? "1 project broken" : "%d projects broken", broken);
        if (broken) text(c, sans, HXU_DP(13), x, base, tmp, cr - x, RED);
        else text(c, sans, HXU_DP(13), x, base, "everything green", cr - x, GREEN);
    }
}

static void commit_focused(void);
static void show_page(int p) {
    if (p == page) return;
    commit_focused();
    hxu_focus(NULL);
    page = p;
    hxu_set_flags(pg_root, page == 0 ? 0 : HXU_HIDDEN, page == 0 ? HXU_HIDDEN : 0);
    hxu_set_flags(pg_nodes, page == 1 ? 0 : HXU_HIDDEN, page == 1 ? HXU_HIDDEN : 0);
    hxu_invalidate(header);
}

static int on_header(hxu_surface *s, hxu_event *e) {
    (void)s;
    if (e->phase != HXU_PHASE_TARGET || e->type != HXU_EV_POINTER_DOWN) return 0;
    hxu_pointer *p = e->data;
    for (int i = 0; i < 2; i++) if (in(tab_r[i], p->x, p->y)) show_page(i);
    return 1;
}

/* ---- buttons ---------------------------------------------------------------------- */
typedef struct { const char *text; int id, hover, down; hxu_color color; } button;

static void draw_button(hxu_surface *s, hxu_canvas *c) {
    button *b = hxu_user(s);
    hxu_rect r = hxu_bounds(s);
    hxu_fill(c, r, HXU_DP(7), b->down ? ALPHA(b->color, 150) : b->hover ? ALPHA(b->color, 110) : ALPHA(b->color, 70));
    hxu_stroke(c, r, HXU_DP(7), HXU_DP(1), ALPHA(b->color, 200));
    if (sans) {
        hxu_unit w = text_w(sans, HXU_DP(13), b->text, -1);
        text(c, sans, HXU_DP(13), (r.w - w) / 2, mid(sans, HXU_DP(13), 0, r.h), b->text, 0, TEXT);
    }
}

static int on_button(hxu_surface *s, hxu_event *e) {
    button *b = hxu_user(s);
    if (e->phase != HXU_PHASE_TARGET) return 0;
    switch (e->type) {
    case HXU_EV_ENTER: b->hover = 1; hxu_invalidate(s); return 0;
    case HXU_EV_LEAVE: b->hover = 0; b->down = 0; hxu_invalidate(s); return 0;
    case HXU_EV_POINTER_DOWN: b->down = 1; hxu_invalidate(s); return 1;
    case HXU_EV_POINTER_UP: {
        hxu_pointer *p = e->data;
        int was = b->down;
        b->down = 0;
        hxu_invalidate(s);
        if (was && in(hxu_bounds(s), p->x, p->y)) hxu_emit(s, EV_CLICK, &b->id, sizeof b->id);
        return 1;
    }
    }
    return 0;
}

static hxu_surface *make_button(hxu_surface *parent, const char *name, const char *label, int id, hxu_color col,
                                hxu_anchor a, hxu_unit l, hxu_unit t, hxu_unit r, hxu_unit bm) {
    static button all[16];                           /* the panel has nine; they live as long as it does */
    static int n;
    button *b = &all[n++ % 16];
    b->text = label; b->id = id; b->color = col;
    return hxu_surface_new(parent, &(hxu_surface_desc){ .name = name, .anchor = a, .l = l, .t = t, .r = r, .b = bm,
                                                        .draw = draw_button, .on = on_button, .user = b });
}

/* the tree's buttons are grayed when they don't apply to the selected node */
static void gray(hxu_surface *s, int off) { hxu_set_flags(s, off ? HXU_GRAYED : 0, off ? 0 : HXU_GRAYED); }
static void refresh_actions(void) {
    const hxcc_node *n = node_by_id(sel_node);
    int st = n ? n->state : -1, mgr = n && n->role != HXCC_ROOT;
    gray(b_approve, st != HXCC_NODE_PENDING);
    gray(b_drain, !mgr || st != HXCC_NODE_ONLINE);
    gray(b_resume, !mgr || st != HXCC_NODE_DRAINING);
    gray(b_remove, !mgr);
}

/* ---- text fields ---------------------------------------------------------------- */
enum { F_SCHED = 1, F_NAME, F_REPO, F_BRANCH, F_PIPE, F_NEW, F_SET };   /* F_SET + NF_*: a [node] setting */
typedef struct {
    char text[256];
    int len, caret, max, id, start;  /* start: the first byte shown, so the caret stays in sight */
    const char *hint;
    int pfile;                       /* the file, and project, the field was filled from (Nodes page) */
    char pname[72];
} field;
#define FIELD_HINT "project  commit main | nightly 03:30 | every 2h"
static field fld = { .max = 64, .id = F_SCHED, .hint = FIELD_HINT };

static int utf8_back(const char *t, int i) { do i--; while (i > 0 && (t[i] & 0xC0) == 0x80); return i < 0 ? 0 : i; }
static int utf8_fwd(const char *t, int n, int i) { do i++; while (i < n && (t[i] & 0xC0) == 0x80); return i > n ? n : i; }

static void field_put(field *f, const char *v) {
    snprintf(f->text, sizeof f->text, "%s", v ? v : "");
    f->len = (int)strlen(f->text);
    if (f->len >= f->max) { f->len = f->max - 1; f->text[f->len] = 0; }
    f->caret = f->len;
    f->start = 0;
}

static void draw_field(hxu_surface *s, hxu_canvas *c) {
    field *f = hxu_user(s);
    hxu_rect r = hxu_bounds(s);
    int focused = hxu_focused(ui) == s;
    hxu_fill(c, r, HXU_DP(6), HXU_RGB(22, 24, 30));
    hxu_stroke(c, r, HXU_DP(6), HXU_DP(focused ? 2 : 1), focused ? ACCENT : LINE);
    if (!sans) return;
    hxu_unit base = mid(sans, HXU_DP(13), 0, r.h), room = r.w - HXU_DP(20);
    if (!f->len && !focused) { text(c, sans, HXU_DP(13), HXU_DP(10), base, f->hint, room, DIM); return; }
    if (f->start > f->caret) f->start = f->caret;
    while (focused && f->start < f->caret && text_w(sans, HXU_DP(13), f->text + f->start, f->caret - f->start) > room)
        f->start = utf8_fwd(f->text, f->len, f->start);
    if (!focused) f->start = 0;
    text(c, sans, HXU_DP(13), HXU_DP(10), base, f->text + f->start, room, TEXT);
    if (focused) {
        hxu_unit cx = HXU_DP(10) + text_w(sans, HXU_DP(13), f->text + f->start, f->caret - f->start);
        hxu_fill(c, (hxu_rect){ cx, HXU_DP(7), HXU_DP(2), r.h - HXU_DP(14) }, 0, ACCENT);
    }
}

static void add_schedule(void) {
    if (!fld.len) { say(1, "%s", "write a schedule: " FIELD_HINT); return; }
    char msg[96];
    snprintf(msg, sizeof msg, "added: %.80s", fld.text);
    if (send(HXCC_CMD_SCHED_ADD, 0, 0, fld.text, msg) == 0) field_put(&fld, "");
    hxu_invalidate(field_s);
}

static void field_enter(field *f);
static void field_commit(field *f);
static void field_escape(field *f);
static void field_typed(field *f);

static int on_field(hxu_surface *s, hxu_event *e) {
    field *f = hxu_user(s);
    if (e->phase != HXU_PHASE_TARGET) return 0;
    switch (e->type) {
    case HXU_EV_FOCUS: hxu_invalidate(s); return 0;
    case HXU_EV_BLUR: field_commit(f); hxu_invalidate(s); return 0;
    case HXU_EV_POINTER_DOWN:
        if (sans) f->caret = f->start + hxu_text_index(sans, HXU_DP(13), f->text + f->start, f->len - f->start,
                                                       ((hxu_pointer *)e->data)->x - HXU_DP(10));
        hxu_invalidate(s);
        return 1;
    case HXU_EV_TEXT: {
        const char *t = ((hxu_text *)e->data)->utf8;
        int n = (int)strlen(t);
        if (f->len + n >= f->max) return 1;
        memmove(f->text + f->caret + n, f->text + f->caret, (size_t)(f->len - f->caret));
        memcpy(f->text + f->caret, t, (size_t)n);
        f->len += n; f->caret += n; f->text[f->len] = 0;
        field_typed(f);
        hxu_invalidate(s);
        return 1;
    }
    case HXU_EV_KEY_DOWN: {
        hxu_key *k = e->data;
        int c = f->caret;
        if (k->mods & HXU_MOD_CTRL) return 0;        /* shortcuts go on to the root */
        switch (k->key) {
        case HXU_KEY_LEFT: f->caret = utf8_back(f->text, c); break;
        case HXU_KEY_RIGHT: f->caret = utf8_fwd(f->text, f->len, c); break;
        case HXU_KEY_HOME: f->caret = 0; break;
        case HXU_KEY_END: f->caret = f->len; break;
        case HXU_KEY_BACKSPACE: case HXU_KEY_DELETE: {
            int a = k->key == HXU_KEY_BACKSPACE ? utf8_back(f->text, c) : c;
            int b = k->key == HXU_KEY_BACKSPACE ? c : utf8_fwd(f->text, f->len, c);
            if (b > a) { memmove(f->text + a, f->text + b, (size_t)(f->len - b + 1)); f->len -= b - a; f->caret = a; }
            break;
        }
        case HXU_KEY_ENTER: field_enter(f); break;
        case HXU_KEY_ESCAPE: field_escape(f); hxu_focus(NULL); break;
        }
        field_typed(f);
        hxu_invalidate(s);
        return 1;
    }
    }
    return 0;
}

static hxu_surface *field_new(hxu_surface *parent, const char *name, field *f, hxu_anchor a, hxu_unit l, hxu_unit t,
                              hxu_unit r, hxu_unit b) {
    return hxu_surface_new(parent, &(hxu_surface_desc){ .name = name, .anchor = a, .l = l, .t = t, .r = r, .b = b,
                                                        .draw = draw_field, .on = on_field, .user = f,
                                                        .flags = HXU_FOCUSABLE });
}

/* ---- the Nodes page: an hxcc folder's settings and projects ---------------- */
static char nf_why[256];             /* else why not */
static int cur_file;                  /* the file shown: 0 hxcc.node, then the nodes */
static int sel_pfile = -1;           /* the selected project: its file and name */
static char sel_pname[72];
static int scroll_proj, hover_proj = -1, scroll_text;
static hxu_rect file_r[16];
static int file_rn;

static hxu_surface *files_s, *plist, *ftext, *fnew_s, *f_s[4];
static hxu_surface *b_padd, *b_premove, *b_revert, *b_save;
static field f_name = { .max = 65, .id = F_NAME, .hint = "one word" };
static field f_repo = { .max = 256, .id = F_REPO, .hint = "git https://example.com/project.git" };
static field f_branch = { .max = 128, .id = F_BRANCH, .hint = "the repository's default branch" };
static field f_pipe = { .max = 256, .id = F_PIPE, .hint = ".hxcc in the repository, or file:path beside the node file" };
static field f_new = { .max = 65, .id = F_NEW, .hint = "new project's name" };
static field *const pfields[4] = { &f_name, &f_repo, &f_branch, &f_pipe };
static const char *const pfield_labels[4] = { "Name", "Repository", "Branch", "Pipeline" };

/* the [node] settings, in the project's place while their row is selected:
 * an empty field's hint is what the node gets without it */
static int sel_set;
static hxu_surface *setrow, *n_s[NF_NKEYS];
static field nfields[NF_NKEYS];
static char nhints[NF_NKEYS][300];
static int hover_set;
static const struct { const char *label, *dflt; int row, right; } nset[NF_NKEYS] = {
    [NF_NAME] = { "Name", "", 0, 0 },
    [NF_SLOTS] = { "Slots", "1", 0, 1 },
    [NF_LABELS] = { "Labels", "none", 1, 2 },        /* the whole width */
    [NF_SHELL] = { "Shell", "sh", 2, 0 },
    [NF_POLL] = { "Poll every", "60s", 2, 1 },
    [NF_HXCI] = { "hxci", "hxci on the PATH", 3, 0 },
    [NF_KEEP] = { "Keep jobs", "200", 3, 1 },
};
#define SETSPLIT HXU_Q16(0.6)                /* where the right column starts */

#define FY0   HXU_DP(48)                     /* the Project card's fields: the first one's top */
#define FSTEP HXU_DP(40)
#define FH    HXU_DP(30)

static const char *file_short(int i) { return i == 0 ? "shared" : nf.files[i].nodename; }

static const nf_project *proj_at(int file, const char *name) {
    int i = nf_ok && file >= 0 ? nfedit_find(&nf, file, name) : -1;
    return i >= 0 ? &nf.projects[i] : NULL;
}
static const nf_project *sel_proj(void) { return proj_at(sel_pfile, sel_pname); }
static int sel_inherited(void) { return sel_proj() && sel_pfile != cur_file; }

static const char *proj_value(const nf_project *p, int id) {
    switch (id) {
    case F_NAME: return p->name;
    case F_REPO: return p->repo;
    case F_BRANCH: return p->branch;
    case F_PIPE: return p->pipeline;
    }
    return "";
}
static const char *field_key(int id) {
    return id == F_NAME ? "name" : id == F_REPO ? "repo" : id == F_BRANCH ? "branch" : "pipeline";
}

/* the rows of the project list: the file's own, then (for a node) the
 * shared ones it doesn't replace, which it gets as they are */
static int prow_n, prow_ix[256], prow_inh[256];
static void prows_order(void) {
    prow_n = 0;
    if (!nf_ok) return;
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < nf.nprojects && prow_n < 256; i++) {
            const nf_project *p = &nf.projects[i];
            if (pass == 0 && p->file != cur_file) continue;
            if (pass == 1 && (cur_file == 0 || p->file != 0 || nfedit_find(&nf, cur_file, p->name) >= 0)) continue;
            prow_ix[prow_n] = i;
            prow_inh[prow_n++] = pass;
        }
}

/* what a file's [node] key comes to: its own, else the shared file's, else
 * the default; from: 0 its own, 1 shared, 2 the default */
static const char *setting(int file, int key, int *from) {
    const char *v = nf.files[file].node[key];
    *from = 0;
    if (v) return v;
    v = file > 0 ? nf.files[0].node[key] : NULL;
    *from = v ? 1 : 2;
    if (v) return v;
    if (key == NF_NAME) return file > 0 ? nf.files[file].nodename : nf.nfiles > 1 ? "each node's folder name" : "root";
    return nset[key].dflt;
}

static void settings_hints(void) {
    for (int k = 0; k < NF_NKEYS; k++) {
        int from = 2;
        const char *v = nf_ok ? setting(cur_file, k, &from) : "";
        if (!nf_ok) nhints[k][0] = 0;
        else if (from == 0) snprintf(nhints[k], sizeof nhints[k], "%s", "left empty in this file");
        else snprintf(nhints[k], sizeof nhints[k], "%.270s (%s)", v, from == 1 ? "shared" : "default");
        nfields[k].hint = nhints[k];
    }
}

static void nodes_redraw(void) {
    settings_hints();
    for (int i = 0; i < NF_NKEYS; i++) if (n_s[i]) hxu_invalidate(n_s[i]);
    hxu_surface *all[] = { files_s, setrow, plist, ftext, hxu_parent(plist), hxu_parent(f_s[0]), hxu_parent(ftext), header,
                           f_s[0], f_s[1], f_s[2], f_s[3] };
    for (size_t i = 0; i < sizeof all / sizeof all[0]; i++) if (all[i]) hxu_invalidate(all[i]);
}

/* text typed in a field and not in the file yet: Save would take it */
static int field_pending(void) {
    hxu_surface *s = hxu_focused(ui);
    for (int i = 0; s && nf_ok && i < NF_NKEYS; i++)
        if (s == n_s[i]) {
            const char *v = nf.files[nfields[i].pfile].node[i];
            return strcmp(nfields[i].text, v ? v : "") != 0;
        }
    for (int i = 0; s && i < 4; i++)
        if (s == f_s[i]) {
            const nf_project *p = proj_at(pfields[i]->pfile, pfields[i]->pname);
            return p && strcmp(pfields[i]->text, proj_value(p, pfields[i]->id)) != 0;
        }
    return 0;
}

static void nodes_buttons(void) {
    const nf_project *p = sel_proj();
    int dirty = nf_ok && (nfedit_dirty(&nf, -1) || field_pending());
    ((button *)hxu_user(b_premove))->text = sel_inherited() ? "Override here" : "Remove";
    gray(b_premove, !p);
    hxu_set_flags(b_premove, sel_set ? HXU_HIDDEN : 0, sel_set ? 0 : HXU_HIDDEN);
    gray(b_save, !dirty);
    gray(b_revert, !dirty);
    gray(b_padd, !nf_ok);
    gray(fnew_s, !nf_ok);
    for (int i = 0; i < 4; i++) {
        gray(f_s[i], !p || sel_inherited());
        hxu_set_flags(f_s[i], sel_set ? HXU_HIDDEN : 0, sel_set ? 0 : HXU_HIDDEN);
    }
    for (int i = 0; i < NF_NKEYS; i++) hxu_set_flags(n_s[i], sel_set ? 0 : HXU_HIDDEN, sel_set ? HXU_HIDDEN : 0);
    hxu_invalidate(b_premove);
}

/* the fields show the selected project, or the file's settings, as they are now */
static void fields_load(void) {
    for (int i = 0; i < NF_NKEYS; i++) {
        field_put(&nfields[i], nf_ok ? nf.files[cur_file].node[i] : "");
        nfields[i].pfile = cur_file;
    }
    const nf_project *p = sel_proj();
    for (int i = 0; i < 4; i++) {
        field_put(pfields[i], p ? proj_value(p, pfields[i]->id) : "");
        pfields[i]->pfile = sel_pfile;
        snprintf(pfields[i]->pname, sizeof pfields[i]->pname, "%s", sel_pname);
    }
    nodes_buttons();
    nodes_redraw();
}

static void select_project(int file, const char *name) {
    sel_set = 0;
    sel_pfile = name ? file : -1;
    snprintf(sel_pname, sizeof sel_pname, "%s", name ? name : "");
    fields_load();
}

static void field_typed(field *f) {
    if (f->id != F_SCHED && f->id != F_NEW) nodes_buttons();
}

static void select_settings(void) {
    sel_pfile = -1;
    sel_pname[0] = 0;
    sel_set = nf_ok;
    fields_load();
}

/* a setting's text into the file it was filled from */
static void setting_commit(field *f) {
    int k = f->id - F_SET;
    if (!nf_ok || f->pfile != cur_file) return;
    const char *was = nf.files[f->pfile].node[k];
    if (!strcmp(f->text, was ? was : "")) return;
    char err[256];
    if (nfedit_set_node(&nf, f->pfile, k, f->text, err, sizeof err)) { say(1, "%s", err); return; }
    field_put(f, nf.files[f->pfile].node[k]);        /* as the file holds it: trimmed */
    nodes_buttons();
    nodes_redraw();
}

/* a project field's text into the node files, for the project it was filled from */
static void field_commit(field *f) {
    if (f->id == F_SCHED || f->id == F_NEW) return;
    if (f->id >= F_SET) { setting_commit(f); return; }
    const nf_project *p = proj_at(f->pfile, f->pname);
    if (!p || f->pfile != cur_file) return;           /* gone, or a shared one seen from a node */
    if (!strcmp(f->text, proj_value(p, f->id))) return;
    char err[256], was[72];
    snprintf(was, sizeof was, "%s", f->pname);
    if (nfedit_set(&nf, f->pfile, was, field_key(f->id), f->text, err, sizeof err)) { say(1, "%s", err); return; }
    if (f->id == F_NAME) {                           /* renamed: every field follows it */
        for (int i = 0; i < 4; i++) snprintf(pfields[i]->pname, sizeof pfields[i]->pname, "%.70s", f->text);
        if (sel_pfile == f->pfile && !strcmp(sel_pname, was)) snprintf(sel_pname, sizeof sel_pname, "%.70s", f->text);
    }
    p = proj_at(f->pfile, f->pname);
    if (p) field_put(f, proj_value(p, f->id));       /* as the file holds it: trimmed */
    nodes_buttons();
    nodes_redraw();
}

/* whatever is being typed in a field goes in before anything else happens */
static void commit_focused(void) {
    hxu_surface *s = hxu_focused(ui);
    for (int i = 0; i < 4; i++) if (s && s == f_s[i]) field_commit(pfields[i]);
    for (int i = 0; i < NF_NKEYS; i++) if (s && s == n_s[i]) field_commit(&nfields[i]);
}

static void add_project(void) {
    char err[256], name[72];
    if (!nf_ok) return;
    if (!f_new.len) { say(1, "%s", "write the new project's name, then Add"); return; }
    snprintf(name, sizeof name, "%.70s", f_new.text);
    if (nfedit_add(&nf, cur_file, name, "", err, sizeof err)) { say(1, "%s", err); return; }
    field_put(&f_new, "");
    select_project(cur_file, name);
    field_put(&f_repo, "git ");                      /* the address is next */
    hxu_focus(f_s[1]);
    say(0, "%s added: its repository is next", name);
}

static void field_enter(field *f) {
    if (f->id == F_SCHED) add_schedule();
    else if (f->id == F_NEW) add_project();
    else { field_commit(f); hxu_focus(NULL); }
}

static void field_escape(field *f) {
    if (f->id >= F_SET) { field_put(f, nf_ok ? nf.files[f->pfile].node[f->id - F_SET] : ""); return; }
    const nf_project *p = proj_at(f->pfile, f->pname);
    if (f->id != F_SCHED && f->id != F_NEW) field_put(f, p ? proj_value(p, f->id) : "");
}

static void remove_or_override(void) {
    char err[256], name[72];
    const nf_project *p = sel_proj();
    if (!p) return;
    snprintf(name, sizeof name, "%s", p->name);
    if (sel_inherited()) {                           /* copy the shared one into this node */
        char repo[256], branch[128], pipe[256];
        snprintf(repo, sizeof repo, "%s", p->repo);
        snprintf(branch, sizeof branch, "%s", p->branch);
        snprintf(pipe, sizeof pipe, "%s", p->pipeline);
        if (nfedit_add(&nf, cur_file, name, repo, err, sizeof err) ||
            (*branch && nfedit_set(&nf, cur_file, name, "branch", branch, err, sizeof err)) ||
            (*pipe && nfedit_set(&nf, cur_file, name, "pipeline", pipe, err, sizeof err))) { say(1, "%s", err); return; }
        select_project(cur_file, name);
        char msg[160];
        snprintf(msg, sizeof msg, "%s now has its own %s", file_short(cur_file), name);
        say(0, "%s", msg);
        return;
    }
    if (nfedit_remove(&nf, sel_pfile, name, err, sizeof err)) { say(1, "%s", err); return; }
    select_project(-1, NULL);
    say(0, "%s removed (Save writes it)", name);
}

static void save_nodes(void) {
    char err[256], msg[160] = "";
    if (!nf_ok) return;
    for (int i = 0; i < nf.nfiles; i++)
        if (nfedit_dirty(&nf, i)) {
            size_t n = strlen(msg);
            snprintf(msg + n, sizeof msg - n, "%s%s", n ? ", " : "saved ", file_short(i));
        }
    if (nfedit_save(&nf, err, sizeof err)) { say(1, "%s", err); return; }
    size_t n = strlen(msg);
    snprintf(msg + n, sizeof msg - n, ": hxcc reads it when it starts");
    say(0, "%s", msg);
    nodes_buttons();
    nodes_redraw();
}

static void revert_nodes(void) {
    char err[256];
    if (!nf_ok) return;
    if (nfedit_reload(&nf, err, sizeof err)) { say(1, "%s", err); return; }
    if (cur_file >= nf.nfiles) cur_file = 0;
    if (!sel_set && !sel_proj()) select_project(-1, NULL);
    else fields_load();
    say(0, "%s", "read again from disk");
}

static void draw_files(hxu_surface *s, hxu_canvas *c) {
    hxu_rect b = hxu_bounds(s);
    hxu_unit x = HXU_DP(12);
    file_rn = 0;
    if (!nf_ok) return;
    for (int i = 0; i < nf.nfiles && i < 16; i++) {
        char label[80];
        snprintf(label, sizeof label, "%s%s", file_short(i), nfedit_dirty(&nf, i) ? " \xe2\x80\xa2" : "");
        hxu_unit w = text_w(sans, HXU_DP(12), label, -1) + HXU_DP(20);
        if (x + w > b.w - HXU_DP(8)) break;
        hxu_rect r = { x, HXU_DP(2), w, b.h - HXU_DP(4) };
        if (i == cur_file) hxu_fill(c, r, r.h / 2, ALPHA(ACCENT, 70));
        else hxu_stroke(c, r, r.h / 2, HXU_DP(1), LINE);
        text(c, sans, HXU_DP(12), r.x + HXU_DP(10), mid(sans, HXU_DP(12), r.y, r.h), label, 0, i == cur_file ? TEXT : DIM);
        file_r[file_rn++] = r;
        x += w + HXU_DP(6);
    }
}

static int on_files(hxu_surface *s, hxu_event *e) {
    if (e->phase != HXU_PHASE_TARGET || e->type != HXU_EV_POINTER_DOWN) return 0;
    hxu_pointer *p = e->data;
    for (int i = 0; i < file_rn; i++)
        if (in(file_r[i], p->x, p->y) && i != cur_file) {
            commit_focused();
            hxu_focus(NULL);
            cur_file = i;
            scroll_proj = scroll_text = 0;
            if (sel_set) select_settings();
            else select_project(-1, NULL);
        }
    hxu_invalidate(s);
    return 1;
}

/* the row above the projects: the file's own [node] settings */
static void draw_setrow(hxu_surface *s, hxu_canvas *c) {
    hxu_rect b = hxu_bounds(s);
    if (!nf_ok) return;
    draw_row_bg(c, b.w, 0, sel_set, hover_set);
    hxu_unit x = HXU_DP(14);
    x += text(c, sans, HXU_DP(13), x, mid(sans, HXU_DP(13), 0, ROW), "Node settings", 0, TEXT) + HXU_DP(10);
    char sum[200];
    int from;
    const char *slots = setting(cur_file, NF_SLOTS, &from);
    snprintf(sum, sizeof sum, "%.20s slot%s, labels %.150s", slots, strcmp(slots, "1") ? "s" : "",
             setting(cur_file, NF_LABELS, &from));
    text(c, sans, HXU_DP(11), x, mid(sans, HXU_DP(11), 0, ROW), sum, b.w - x - HXU_DP(12), DIM);
}

static int on_setrow(hxu_surface *s, hxu_event *e) {
    if (e->phase != HXU_PHASE_TARGET) return 0;
    if (e->type == HXU_EV_ENTER || e->type == HXU_EV_LEAVE) { hover_set = e->type == HXU_EV_ENTER; hxu_invalidate(s); }
    if (e->type != HXU_EV_POINTER_DOWN) return 0;
    commit_focused();
    hxu_focus(NULL);
    select_settings();
    return 1;
}

static void draw_plist(hxu_surface *s, hxu_canvas *c) {
    hxu_rect b = hxu_bounds(s);
    if (!nf_ok) {
        text(c, sans, HXU_DP(13), HXU_DP(12), HXU_DP(20), "No node files open.", 0, TEXT);
        text(c, sans, HXU_DP(12), HXU_DP(12), HXU_DP(42), "Start the panel with --dir DIR, or set HXCC_DIR.", b.w - HXU_DP(24), DIM);
        text(c, sans, HXU_DP(12), HXU_DP(12), HXU_DP(62), nf_why, b.w - HXU_DP(24), DIM);
        return;
    }
    prows_order();
    clamp_scroll(&scroll_proj, prow_n, rows_visible(s, 0));
    scrollbar(c, b, 0, scroll_proj, prow_n, rows_visible(s, 0));
    for (int r = scroll_proj; r < prow_n; r++) {
        hxu_unit y = row_y(r, 0, scroll_proj);
        if (y + ROW > b.h) break;
        const nf_project *p = &nf.projects[prow_ix[r]];
        draw_row_bg(c, b.w, y, p->file == sel_pfile && !strcmp(p->name, sel_pname), r == hover_proj);
        hxu_unit base = mid(sans, HXU_DP(13), y, ROW), x = HXU_DP(14);
        x += text(c, sans, HXU_DP(13), x, base, p->name, HXU_DP(120), prow_inh[r] ? DIM : TEXT) + HXU_DP(10);
        hxu_unit right = b.w - HXU_DP(12);
        if (prow_inh[r]) {
            chip(c, (hxu_rect){ right - HXU_DP(56), y + HXU_DP(7), HXU_DP(56), ROW - HXU_DP(14) }, "shared", GRAY);
            right -= HXU_DP(64);
        } else if (cur_file > 0 && nfedit_find(&nf, 0, p->name) >= 0) {
            chip(c, (hxu_rect){ right - HXU_DP(70), y + HXU_DP(7), HXU_DP(70), ROW - HXU_DP(14) }, "overrides", YELLOW);
            right -= HXU_DP(78);
        }
        const char *url = strchr(p->repo, ' ');
        if (right - x > HXU_DP(30))
            text(c, sans, HXU_DP(11), x, mid(sans, HXU_DP(11), y, ROW), url ? url + 1 : p->repo, right - x - HXU_DP(4), DIM);
    }
    if (!prow_n) text(c, sans, HXU_DP(13), HXU_DP(12), HXU_DP(20), "No projects here yet: add one below.", 0, DIM);
}

static int on_plist(hxu_surface *s, hxu_event *e) {
    if (e->phase != HXU_PHASE_TARGET) return 0;
    hxu_pointer *p = e->data;
    prows_order();
    switch (e->type) {
    case HXU_EV_WHEEL: return wheel(&scroll_proj, e, prow_n, rows_visible(s, 0));
    case HXU_EV_POINTER_MOVE: case HXU_EV_LEAVE: {
        int r = e->type == HXU_EV_LEAVE ? -1 : row_at(p->y, 0, scroll_proj, prow_n);
        if (r != hover_proj) { hover_proj = r; hxu_invalidate(s); }
        return 0;
    }
    case HXU_EV_POINTER_DOWN: {
        commit_focused();
        hxu_focus(NULL);
        prows_order();                               /* a rename may have moved the rows */
        int r = row_at(p->y, 0, scroll_proj, prow_n);
        if (r >= 0) { char name[72]; snprintf(name, sizeof name, "%s", nf.projects[prow_ix[r]].name);
                      select_project(nf.projects[prow_ix[r]].file, name); }
        else select_project(-1, NULL);
        return 1;
    }
    }
    return 0;
}

static void draw_ftext(hxu_surface *s, hxu_canvas *c) {
    hxu_rect b = hxu_bounds(s);
    if (!nf_ok) return;
    hxu_font *f = mono ? mono : sans;
    const char *t = nf.files[cur_file].text;
    int fit = (int)(b.h / LOGH), line = 0;
    if (!*t) { text(c, sans, HXU_DP(12), HXU_DP(12), HXU_DP(20), "Empty: Save writes it.", 0, DIM); return; }
    int total = 0;
    for (const char *q = t; *q; q++) total += *q == '\n';
    if (scroll_text > total - fit) scroll_text = total - fit;
    if (scroll_text < 0) scroll_text = 0;
    for (const char *q = t; *q && line < scroll_text + fit; line++) {
        const char *eol = strchr(q, '\n');
        int n = eol ? (int)(eol - q) : (int)strlen(q);
        if (line >= scroll_text) {
            char num[16], buf[300];
            snprintf(num, sizeof num, "%d", line + 1);
            snprintf(buf, sizeof buf, "%.*s", n, q);
            hxu_unit base = (hxu_unit)(line - scroll_text + 1) * LOGH - HXU_DP(3);
            text_right(c, f, HXU_DP(11), HXU_DP(36), base, num, ALPHA(DIM, 140));
            const char *k = buf;
            while (*k == ' ' || *k == '\t') k++;
            hxu_color col = *k == '#' ? GRAY : *k == '[' ? ACCENT : TEXT;
            text(c, f, HXU_DP(12), HXU_DP(46), base, buf, b.w - HXU_DP(56), col);
        }
        q = eol ? eol + 1 : q + n;
    }
}

static int on_ftext(hxu_surface *s, hxu_event *e) {
    if (e->phase != HXU_PHASE_TARGET || e->type != HXU_EV_WHEEL) return 0;
    hxu_pointer *p = e->data;
    scroll_text += p->wheel_y > 0 ? -3 : p->wheel_y < 0 ? 3 : 0;
    if (scroll_text < 0) scroll_text = 0;
    hxu_invalidate(s);
    return 1;
}

static void draw_pcard(hxu_surface *s, hxu_canvas *c) {
    char note[96] = "";
    if (nf_ok) {
        int own = 0;
        for (int i = 0; i < nf.nprojects; i++) own += nf.projects[i].file == cur_file;
        if (own == 1) snprintf(note, sizeof note, "1 in %s", file_short(cur_file));
        else snprintf(note, sizeof note, "%d in %s", own, file_short(cur_file));
    }
    card(c, s, "Projects", nf_ok ? note : NULL);
}

static void draw_dcard(hxu_surface *s, hxu_canvas *c) {
    hxu_rect b = hxu_bounds(s);
    const nf_project *p = sel_proj();
    char note[96] = "";
    if (p && sel_inherited()) snprintf(note, sizeof note, "from hxcc.node: shared, read-only here");
    else if (p) snprintf(note, sizeof note, "in %s", nf.files[sel_pfile].label);
    if (sel_set) {
        if (cur_file > 0) snprintf(note, sizeof note, "in %.60s: empty uses the value shown", nf.files[cur_file].label);
        else snprintf(note, sizeof note, "%s", nf.nfiles > 1 ? "in hxcc.node: for every node without its own" : "in hxcc.node");
    }
    card(c, s, sel_set ? "Node settings" : "Project", p || sel_set ? note : nf_ok ? "pick one, or add one" : NULL);
    for (int i = 0; sel_set && i < NF_NKEYS; i++)
        text(c, sans, HXU_DP(13), nset[i].right == 1 ? (hxu_unit)((int64_t)b.w * SETSPLIT / 65536) + HXU_DP(16) : HXU_DP(16),
             mid(sans, HXU_DP(13), FY0 + (hxu_unit)nset[i].row * FSTEP, FH), nset[i].label, 0, DIM);
    for (int i = 0; !sel_set && i < 4; i++)
        text(c, sans, HXU_DP(13), HXU_DP(16), mid(sans, HXU_DP(13), FY0 + (hxu_unit)i * FSTEP, FH), pfield_labels[i], 0,
             p ? DIM : ALPHA(DIM, 120));
    if (!nf_ok) return;
    hxu_unit y = FY0 + 4 * FSTEP + HXU_DP(4);         /* the check: as hxcc would read the files */
    if (nf.check[0]) {
        hxu_fill_ellipse(c, (hxu_rect){ HXU_DP(16), y + HXU_DP(6), HXU_DP(8), HXU_DP(8) }, RED);
        text(c, sans, HXU_DP(12), HXU_DP(32), y + HXU_DP(14), nf.check, b.w - HXU_DP(48), RED);
    } else {
        hxu_fill_ellipse(c, (hxu_rect){ HXU_DP(16), y + HXU_DP(6), HXU_DP(8), HXU_DP(8) }, GREEN);
        text(c, sans, HXU_DP(12), HXU_DP(32), y + HXU_DP(14),
             nf.nfiles > 1 ? "hxcc reads every node here" : "hxcc reads this node", b.w - HXU_DP(48), GREEN);
    }
}

static void draw_fcard(hxu_surface *s, hxu_canvas *c) {
    if (!nf_ok) { card(c, s, "File", NULL); return; }
    const nf_file *f = &nf.files[cur_file];
    card(c, s, f->label, nfedit_dirty(&nf, cur_file) ? "unsaved changes" : f->exists ? "as on disk" : "not written yet");
}

/* ---- the clock: pull the view, redraw what changed ------------------------------ */
static void tick(void) {
    link_->poll(link_, mono_ms());
    hxu_invalidate(header);                          /* the clock moves */
    if (V()->version == seen_version) return;
    seen_version = V()->version;
    if (!job_by_id(sel_job)) {                       /* nothing picked, or it was dropped: the newest running */
        sel_job = -1;
        for (int i = 0; i < V()->njobs; i++)
            if (V()->jobs[i].state == HXCC_JOB_RUNNING && V()->jobs[i].id > sel_job) sel_job = V()->jobs[i].id;
    }
    if (sel_node >= 0 && !node_by_id(sel_node)) sel_node = -1;
    refresh_actions();
    hxu_surface *all[] = { tree, sched, jobs, logv, hxu_parent(tree), hxu_parent(sched), hxu_parent(jobs), hxu_parent(logv) };
    for (size_t i = 0; i < sizeof all / sizeof all[0]; i++) hxu_invalidate(all[i]);
}

static int on_root(hxu_surface *s, hxu_event *e) {
    (void)s;
    if (e->type == HXU_EV_WAKE) {
        tick();
        hxu_wake_at(ui, hxu_time_us(ui) + 250000);
        return 1;
    }
    if (e->type == EV_CLICK && e->phase == HXU_PHASE_BUBBLE) {
        const hxcc_node *n = node_by_id(sel_node);
        char name[HXCC_NAME + 32] = "";
        int id = *(int *)e->data;
        if (id >= B_PADD) {                          /* the Nodes page's */
            commit_focused();
            if (id != B_PADD) hxu_focus(NULL);
            switch (id) {
            case B_PADD: add_project(); break;
            case B_PREMOVE: remove_or_override(); break;
            case B_REVERT: revert_nodes(); break;
            case B_SAVE: save_nodes(); break;
            }
            nodes_buttons();
            nodes_redraw();
            return 1;
        }
        if (n) snprintf(name, sizeof name, "%s", n->name);
        switch (id) {
        case B_APPROVE: strcat(name, " enrolled"); send(HXCC_CMD_APPROVE, sel_node, 0, NULL, name); break;
        case B_DRAIN: strcat(name, " draining"); send(HXCC_CMD_DRAIN, sel_node, 0, NULL, name); break;
        case B_RESUME: strcat(name, " taking jobs again"); send(HXCC_CMD_RESUME, sel_node, 0, NULL, name); break;
        case B_REMOVE: strcat(name, " removed"); send(HXCC_CMD_REMOVE, sel_node, 0, NULL, name); break;
        case B_ADD: add_schedule(); break;
        }
        refresh_actions();
        hxu_invalidate(tree);
        return 1;
    }
    if (e->type == HXU_EV_KEY_DOWN && e->phase != HXU_PHASE_CAPTURE) {
        hxu_key *k = e->data;
        if ((k->mods & HXU_MOD_CTRL) && k->key == 'q') hxu_quit(ui, 0);
    }
    return 0;
}

/* ---- layout ----------------------------------------------------------------------- */
static hxu_surface *card_new(hxu_surface *R, const char *name, hxu_draw_fn draw, hxu_anchor a, hxu_unit l, hxu_unit t,
                             hxu_unit r, hxu_unit b) {
    return hxu_surface_new(R, &(hxu_surface_desc){ .name = name, .anchor = a, .l = l, .t = t, .r = r, .b = b, .draw = draw });
}

static hxu_surface *list_new(hxu_surface *card_, const char *name, hxu_draw_fn draw, hxu_handler on, hxu_unit t,
                             hxu_unit b) {
    return hxu_surface_new(card_, &(hxu_surface_desc){ .name = name, .anchor = HXU_STRETCH, .l = HXU_DP(4), .t = t,
                                                       .r = HXU_DP(-4), .b = b, .draw = draw, .on = on, .flags = HXU_CLIP });
}

static void build(void) {
    hxu_surface *R = hxu_root(ui);
    hxu_set_handler(R, on_root);
    const hxu_unit G = HXU_DP(12), TOP = HXU_DP(48), LEFT = HXU_DP(380);

    header = hxu_surface_new(R, &(hxu_surface_desc){ .name = "header", .anchor = HXU_STRETCH_H(0), .b = TOP,
                                                     .draw = draw_header, .on = on_header });
    pg_root = hxu_surface_new(R, &(hxu_surface_desc){ .name = "root", .anchor = HXU_STRETCH, .t = TOP });
    pg_nodes = hxu_surface_new(R, &(hxu_surface_desc){ .name = "nodes", .anchor = HXU_STRETCH, .t = TOP,
                                                         .flags = HXU_HIDDEN });

    /* left: the tree, its buttons under it */
    hxu_surface *tc = card_new(pg_root, "treecard", draw_tree_card, (hxu_anchor){ 0, 0, 0, 65536 }, G, G, LEFT, -G);
    tree = list_new(tc, "tree", draw_tree, on_tree, HXU_DP(40), HXU_DP(-54));
    const char *names[4] = { "approve", "drain", "resume", "remove" }, *labels[4] = { "Approve", "Drain", "Resume", "Remove" };
    const int ids[4] = { B_APPROVE, B_DRAIN, B_RESUME, B_REMOVE };
    const hxu_color cols[4] = { GREEN, YELLOW, ACCENT, RED };
    hxu_surface *bs[4];
    for (int i = 0; i < 4; i++) {                    /* four equal buttons across the bottom */
        int32_t x0 = HXU_Q16(i / 4.0), x1 = HXU_Q16((i + 1) / 4.0);
        bs[i] = make_button(tc, names[i], labels[i], ids[i], cols[i], (hxu_anchor){ x0, 65536, x1, 65536 },
                            i ? HXU_DP(4) : HXU_DP(12), HXU_DP(-44), i < 3 ? HXU_DP(-4) : HXU_DP(-12), HXU_DP(-12));
    }
    b_approve = bs[0]; b_drain = bs[1]; b_resume = bs[2]; b_remove = bs[3];

    /* right: schedules on top, jobs in the middle, the log at the bottom */
    const hxu_unit SCHED_H = HXU_DP(330), LOG_H = HXU_DP(170);
    hxu_surface *sc = card_new(pg_root, "schedcard", draw_sched_card, HXU_STRETCH_H(0), LEFT + G, G, -G, G + SCHED_H);
    sched = list_new(sc, "sched", draw_sched, on_sched, HXU_DP(40), HXU_DP(-54));
    field_s = field_new(sc, "field", &fld, (hxu_anchor){ 0, 65536, 65536, 65536 }, HXU_DP(12), HXU_DP(-44), HXU_DP(-140),
                        HXU_DP(-12));
    make_button(sc, "add", "Add schedule", B_ADD, ACCENT, HXU_PIN(1, 1), HXU_DP(-128), HXU_DP(-44), HXU_DP(-12), HXU_DP(-12));

    hxu_surface *jc = card_new(pg_root, "jobscard", draw_jobs_card, HXU_STRETCH, LEFT + G, G + SCHED_H + G, -G, -(G + LOG_H + G));
    jobs = list_new(jc, "jobs", draw_jobs, on_jobs, HXU_DP(40), HXU_DP(-8));

    hxu_surface *lc = card_new(pg_root, "logcard", draw_log_card, HXU_STRETCH_H(1), LEFT + G, -(G + LOG_H), -G, -G);
    logv = list_new(lc, "log", draw_log, NULL, HXU_DP(40), HXU_DP(-8));

    /* the Nodes page: the projects on the left, the selected one and the file on the right */
    const hxu_unit DH = HXU_DP(300);
    hxu_surface *pc = card_new(pg_nodes, "pcard", draw_pcard, (hxu_anchor){ 0, 0, 0, 65536 }, G, G, LEFT, -G);
    files_s = hxu_surface_new(pc, &(hxu_surface_desc){ .name = "files", .anchor = HXU_STRETCH_H(0), .l = HXU_DP(4),
                                                       .t = HXU_DP(40), .r = HXU_DP(-4), .b = HXU_DP(70),
                                                       .draw = draw_files, .on = on_files });
    setrow = hxu_surface_new(pc, &(hxu_surface_desc){ .name = "settings", .anchor = HXU_STRETCH_H(0), .l = HXU_DP(4),
                                                      .t = HXU_DP(78), .r = HXU_DP(-4), .b = HXU_DP(78) + ROW,
                                                      .draw = draw_setrow, .on = on_setrow });
    plist = list_new(pc, "plist", draw_plist, on_plist, HXU_DP(78) + ROW + HXU_DP(6), HXU_DP(-54));
    fnew_s = field_new(pc, "fnew", &f_new, (hxu_anchor){ 0, 65536, 65536, 65536 }, HXU_DP(12), HXU_DP(-44), HXU_DP(-100),
                       HXU_DP(-12));
    b_padd = make_button(pc, "padd", "Add", B_PADD, ACCENT, HXU_PIN(1, 1), HXU_DP(-88), HXU_DP(-44), HXU_DP(-12), HXU_DP(-12));

    hxu_surface *dc = card_new(pg_nodes, "dcard", draw_dcard, HXU_STRETCH_H(0), LEFT + G, G, -G, G + DH);
    static const char *fnames[4] = { "name", "repo", "branch", "pipeline" };
    for (int i = 0; i < 4; i++)
        f_s[i] = field_new(dc, fnames[i], pfields[i], HXU_STRETCH_H(0), HXU_DP(120), FY0 + (hxu_unit)i * FSTEP, HXU_DP(-16),
                           FY0 + (hxu_unit)i * FSTEP + FH);
    static const char *nnames[NF_NKEYS] = { "nname", "slots", "labels", "shell", "poll", "hxci", "keep" };
    for (int i = 0; i < NF_NKEYS; i++) {             /* two columns, in the project's fields' place */
        int right = nset[i].right;
        hxu_unit y = FY0 + (hxu_unit)nset[i].row * FSTEP;
        nfields[i].id = F_SET + i;
        nfields[i].max = i == NF_SLOTS || i == NF_POLL || i == NF_KEEP ? 16 : 256;
        n_s[i] = field_new(dc, nnames[i], &nfields[i],
                           (hxu_anchor){ right == 1 ? SETSPLIT : 0, 0, right == 0 ? SETSPLIT : 65536, 0 },
                           right == 1 ? HXU_DP(100) : HXU_DP(120), y, right == 0 ? 0 : HXU_DP(-16), y + FH);
    }
    b_premove = make_button(dc, "premove", "Remove", B_PREMOVE, RED, HXU_PIN(0, 1), HXU_DP(16), HXU_DP(-44), HXU_DP(146),
                            HXU_DP(-12));
    b_revert = make_button(dc, "revert", "Revert", B_REVERT, YELLOW, HXU_PIN(1, 1), HXU_DP(-232), HXU_DP(-44), HXU_DP(-124),
                           HXU_DP(-12));
    b_save = make_button(dc, "save", "Save", B_SAVE, GREEN, HXU_PIN(1, 1), HXU_DP(-112), HXU_DP(-44), HXU_DP(-16),
                         HXU_DP(-12));

    hxu_surface *fc = card_new(pg_nodes, "fcard", draw_fcard, HXU_STRETCH, LEFT + G, G + DH + G, -G, -G);
    ftext = list_new(fc, "ftext", draw_ftext, on_ftext, HXU_DP(40), HXU_DP(-8));
    select_settings();
    refresh_actions();
}

/* ---- replay spots: rows and the buttons in them, by name ----------------------------
 *   /treecard/tree#node.NAME       a node's row
 *   /schedcard/sched#toggle.N      the Nth schedule's switch (also run.N, delete.N)
 *   /schedcard/sched#run.PROJECT   the first schedule of PROJECT's Run now
 *   /jobscard/jobs#cancel.PROJECT  the Cancel of PROJECT's newest live job (also job.PROJECT)
 *   (those under /root); /header#tab.root and tab.nodes, the pages
 *   /nodes/pcard/plist#project.NAME   a project's row (the file shown)
 *   (/nodes/pcard/settings is the row above them, for the [node] settings)
 *   /nodes/pcard/files#file.N         the Nth file: 0 hxcc.node, then the nodes */
static int spot(hxu_surface *s, const char *name, hxu_rect *r, void *ctx) {
    (void)ctx;
    const char *dot = strchr(name, '.');
    if (!dot) return -1;
    const char *arg = dot + 1;
    size_t kn = (size_t)(dot - name);
    hxu_unit w = hxu_bounds(s).w;
    if (s == header && kn == 3 && !strncmp(name, "tab", 3)) {
        int i = !strcmp(arg, "root") ? 0 : !strcmp(arg, "nodes") ? 1 : -1;
        if (i < 0 || !tab_r[i].w) return -1;
        *r = tab_r[i];
        return 0;
    }
    if (s == files_s && kn == 4 && !strncmp(name, "file", 4)) {
        int i = atoi(arg);
        if (i < 0 || i >= file_rn) return -1;
        *r = file_r[i];
        return 0;
    }
    if (s == plist && kn == 7 && !strncmp(name, "project", 7)) {
        prows_order();
        for (int i = 0; i < prow_n; i++)
            if (!strcmp(nf.projects[prow_ix[i]].name, arg)) {
                if (i < scroll_proj || i >= scroll_proj + rows_visible(s, 0)) scroll_proj = i;
                *r = (hxu_rect){ 0, row_y(i, 0, scroll_proj), w, ROW };
                return 0;
            }
        return -1;
    }
    if (s == tree && kn == 4 && !strncmp(name, "node", 4)) {
        tree_order();
        for (int i = 0; i < tree_n; i++)
            if (!strcmp(V()->nodes[tree_ix[i]].name, arg)) {
                if (i < scroll_tree || i >= scroll_tree + rows_visible(s, 0)) scroll_tree = i;
                *r = (hxu_rect){ 0, row_y(i, 0, scroll_tree), w, ROW };
                return 0;
            }
    }
    if (s == sched) {
        int row = -1;
        if (*arg >= '0' && *arg <= '9') row = atoi(arg);
        else for (int i = 0; i < V()->nsched && row < 0; i++) if (!strcmp(V()->sched[i].project, arg)) row = i;
        if (row < 0 || row >= V()->nsched) return -1;
        if (row < scroll_sched || row >= scroll_sched + rows_visible(s, COLH)) scroll_sched = row;
        hxu_unit y = row_y(row, COLH, scroll_sched);
        if (kn == 6 && !strncmp(name, "toggle", 6)) { *r = sched_toggle(y); return 0; }
        if (kn == 3 && !strncmp(name, "run", 3)) { *r = sched_run(w, y); return 0; }
        if (kn == 6 && !strncmp(name, "delete", 6)) { *r = sched_del(w, y); return 0; }
    }
    if (s == jobs) {
        jobs_order();
        int row = -1, best = -1;
        for (int i = 0; i < jobs_n; i++) {
            const hxcc_job *j = &V()->jobs[jobs_ix[i]];
            if (!strcmp(j->project, arg) && j->state <= HXCC_JOB_RUNNING && j->id > best) { best = j->id; row = i; }
        }
        if (row < 0) return -1;
        if (row < scroll_jobs || row >= scroll_jobs + rows_visible(s, COLH)) scroll_jobs = row;
        hxu_unit y = row_y(row, COLH, scroll_jobs);
        if (kn == 6 && !strncmp(name, "cancel", 6)) { *r = jobs_cancel(w, y); return 0; }
        if (kn == 3 && !strncmp(name, "job", 3)) { *r = (hxu_rect){ 0, y, w / 2, ROW }; return 0; }
    }
    return -1;
}

/* ---- fonts, screenshots, main -------------------------------------------------------- */
static hxu_font *load_font(const char *env, const char **paths, int n) {
    const char *path = getenv(env);
    FILE *f = path ? fopen(path, "rb") : NULL;
    for (int i = 0; !f && i < n; i++) f = fopen(paths[i], "rb");
    if (!f) return NULL;
    hxu_font *font = NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *ttf = sz > 0 ? malloc((size_t)sz) : NULL;  /* kept for the font's life: hxui doesn't copy it */
    if (ttf && fread(ttf, 1, (size_t)sz, f) == (size_t)sz) font = hxu_font_new(ui, ttf, (size_t)sz, 0);
    fclose(f);
    return font;
}

static int write_shot(const char *path) {
    int w, h;
    hxu_size_px(ui, &w, &h);
    uint32_t *px = malloc(sizeof(uint32_t) * (size_t)w * (size_t)h);
    FILE *f = px && hxu_screenshot(ui, px) == 0 ? fopen(path, "wb") : NULL;
    if (!f) { free(px); fprintf(stderr, "screenshot failed\n"); return -1; }
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    for (int i = 0; i < w * h; i++) {
        unsigned char b[3] = { (unsigned char)(px[i] >> 16), (unsigned char)(px[i] >> 8), (unsigned char)px[i] };
        fwrite(b, 1, 3, f);
    }
    fclose(f);
    free(px);
    return 0;
}

/* run the UI with our own clock: n frames, the root's time moving step_ms a frame */
static void run_frames(int n, int step_ms) {
    for (int i = 0; i < n; i++) {
        fake_mono += step_ms;
        tick();
        hxu_step(ui, 0);
    }
}

/* "hxql nightly 03:30" as replay text events, a character at a time */
static void script_text(char *out, size_t n, int frame, const char *s) {
    for (; *s; s++) {
        size_t len = strlen(out);
        snprintf(out + len, n - len, "%d text %02x\n", frame, (unsigned char)*s);
    }
}

/* ---- the Nodes page's self-test: an hxcc folder of its own ------------------- */
static const char selftest_shared[] =
    "# hxcc.node: the self-test's node files\n"
    "[node]\n"
    "name  = selftest\n"
    "slots = 2\n"
    "\n"
    "# the operating system\n"
    "[project os]\n"
    "repo   = git https://example.com/os.git    # the main one\n"
    "branch = main\n"
    "\n"
    "[project hxci]\n"
    "repo = git https://example.com/hxci.git\n"
    "\n"
    "# going away\n"
    "[project lib]\n"
    "repo = git https://example.com/lib.git\n";
static const char selftest_inst[] =
    "[node]\n"
    "name   = win02-a\n"
    "labels = windows msys2\n";

/* writes the folder (dir/hxcc.node, dir/nodes/win02-a/hxcc.node) */
static int selftest_nodes_make(const char *dir) {
    char *inst = hx_path_join(dir, "nodes/win02-a"), *a = hx_path_join(dir, "hxcc.node"),
         *b = hx_path_join(inst, "hxcc.node");
    plat_rmtree(dir);
    int rc = plat_mkdirs(inst) || hx_write_file(a, selftest_shared) || hx_write_file(b, selftest_inst);
    free(inst); free(a); free(b);
    return rc ? -1 : 0;
}

/* lines that clear the field (End, then backspace) and type s, Enter last */
static void script_retype(char *out, size_t n, int frame, int clear, const char *s, int enter) {
    size_t len = strlen(out);
    snprintf(out + len, n - len, "%d key down %u 0 0 0\n", frame, (unsigned)HXU_KEY_END);
    for (int i = 0; i < clear; i++) { len = strlen(out); snprintf(out + len, n - len, "%d key down 8 0 0 0\n", frame); }
    script_text(out, n, frame + 1, s);
    if (enter) { len = strlen(out); snprintf(out + len, n - len, "%d key down 13 0 0 0\n", frame + 2); }
}

static void script_click(char *out, size_t n, int frame, const char *path) {
    size_t len = strlen(out);
    snprintf(out + len, n - len, "%d down %s 0.5 0.5 1\n%d up %s 0.5 0.5 1\n", frame, path, frame + 1, path);
}

static int selftest_nodes(void) {
    static char script[16384];
    if (!nf_ok) { printf("FAIL nodes open (%s)\n", nf_why); return 1; }
    snprintf(script, sizeof script, "# hxui 2\n");
    script_click(script, sizeof script, 2, "/header#tab.nodes");
    script_click(script, sizeof script, 4, "/nodes/pcard/plist#project.os");
    script_click(script, sizeof script, 6, "/nodes/dcard/branch");      /* main -> release */
    script_retype(script, sizeof script, 8, 8, "release", 1);
    script_click(script, sizeof script, 12, "/nodes/dcard/name");       /* os -> kernel */
    script_retype(script, sizeof script, 14, 8, "kernel", 1);
    script_click(script, sizeof script, 18, "/nodes/pcard/plist#project.lib");
    script_click(script, sizeof script, 20, "/nodes/dcard/premove");    /* lib goes */
    script_click(script, sizeof script, 22, "/nodes/pcard/fnew");       /* a new project */
    script_text(script, sizeof script, 24, "tools");
    script_click(script, sizeof script, 26, "/nodes/pcard/padd");       /* its repository field takes the focus */
    script_text(script, sizeof script, 29, "https://example.com/tools.git");
    size_t len = strlen(script);
    snprintf(script + len, sizeof script - len, "30 key down 13 0 0 0\n");
    script_click(script, sizeof script, 32, "/nodes/pcard/files#file.1");   /* the node */
    script_click(script, sizeof script, 34, "/nodes/pcard/plist#project.hxci");  /* shared: read-only here */
    script_click(script, sizeof script, 36, "/nodes/dcard/premove");    /* "Override here" */
    script_click(script, sizeof script, 38, "/nodes/dcard/branch");
    script_text(script, sizeof script, 40, "dev");                        /* no Enter: Save takes it */
    script_click(script, sizeof script, 42, "/nodes/dcard/save");
    int bad = hxu_replay(ui, script);
    for (int i = 0; i < 120 && hxu_replaying(ui); i++) run_frames(1, 100);
    run_frames(10, 100);
    int missed = hxu_replay_missed(ui);

    /* the node's settings: a bad one keeps Save from writing any of them */
    char *before = nf.nfiles > 1 ? hx_read_file(nf.files[1].path, NULL) : NULL;
    snprintf(script, sizeof script, "# hxui 2\n");
    script_click(script, sizeof script, 2, "/nodes/pcard/settings");
    script_click(script, sizeof script, 4, "/nodes/dcard/slots");         /* empty here: 2, shared */
    script_text(script, sizeof script, 6, "4");
    script_click(script, sizeof script, 8, "/nodes/dcard/labels");
    script_retype(script, sizeof script, 10, 5, "msvc", 1);               /* msys2 -> msvc */
    script_click(script, sizeof script, 14, "/nodes/dcard/keep");
    script_text(script, sizeof script, 16, "lots");
    script_click(script, sizeof script, 18, "/nodes/dcard/save");
    int bad2 = hxu_replay(ui, script);
    for (int i = 0; i < 120 && hxu_replaying(ui); i++) run_frames(1, 100);
    int missed2 = hxu_replay_missed(ui);
    char *after = nf.nfiles > 1 ? hx_read_file(nf.files[1].path, NULL) : NULL;
    int refused = !strcmp(nf.check, "win02-a: [node] keep = lots: 1 to 1000000") && nfedit_dirty(&nf, 1) &&
                  before && after && !strcmp(before, after);
    free(before);
    free(after);
    snprintf(script, sizeof script, "# hxui 2\n");
    script_click(script, sizeof script, 2, "/nodes/dcard/keep");          /* cleared: the default again */
    script_retype(script, sizeof script, 4, 4, "", 1);
    script_click(script, sizeof script, 8, "/nodes/dcard/save");
    script_click(script, sizeof script, 10, "/nodes/pcard/files#file.0"); /* the shared file's */
    script_click(script, sizeof script, 12, "/nodes/dcard/poll");
    script_text(script, sizeof script, 14, "5m");
    script_click(script, sizeof script, 16, "/nodes/dcard/save");
    script_click(script, sizeof script, 18, "/nodes/pcard/files#file.1");
    bad2 += hxu_replay(ui, script);
    for (int i = 0; i < 120 && hxu_replaying(ui); i++) run_frames(1, 100);
    run_frames(10, 100);
    missed2 += hxu_replay_missed(ui);

    char *shared = hx_read_file(nf.files[0].path, NULL), *inst = nf.nfiles > 1 ? hx_read_file(nf.files[1].path, NULL) : NULL;
    nodeconf st;
    char err[256] = "";
    int loads = nodeconf_load(nf.dir, "win02-a", &st, err, sizeof err) == 0;
    const nc_project *tools = loads ? nodeconf_project(&st, "tools") : NULL, *hx = loads ? nodeconf_project(&st, "hxci") : NULL;
    struct { const char *what; int ok; } checks[] = {
        { "nodes: script parsed", bad == 0 },
        { "nodes: every spot found", missed == 0 },
        { "nodes: the Nodes page shown", page == 1 },
        { "nodes: saved, nothing left unsaved", !nfedit_dirty(&nf, -1) },
        { "nodes: os renamed kernel, on release, comments kept",
          shared && strstr(shared, "# the operating system\n[project kernel]\n"
                                   "repo   = git https://example.com/os.git    # the main one\nbranch = release\n") },
        { "nodes: lib removed with its comment", shared && !strstr(shared, "lib") && !strstr(shared, "going away") },
        { "nodes: tools added", shared && strstr(shared, "[project tools]\nrepo = git https://example.com/tools.git\n") },
        { "nodes: hxci overridden in win02-a, on dev",
          inst && strstr(inst, "[project hxci]\nrepo = git https://example.com/hxci.git\nbranch = dev\n") },
        { "settings: scripts parsed, every spot found", bad2 == 0 && missed2 == 0 },
        { "settings: keep = lots flagged, nothing written", refused },
        { "settings: slots and labels saved, keep gone",
          inst && !strncmp(inst, "[node]\nname   = win02-a\nlabels = windows msvc\nslots = 4\n", 55) && !strstr(inst, "keep") },
        { "settings: poll in the shared file, its slots kept",
          shared && strstr(shared, "slots = 2\npoll = 5m\n") },
        { "settings: win02-a gets both", loads && st.slots == 4 && st.poll_s == 300 && st.keep == 200 },
        { "settings: an empty field shows the shared value", !strcmp(nfields[NF_POLL].hint, "5m (shared)") &&
                                                             !strcmp(nfields[NF_KEEP].hint, "200 (default)") },
        { "nodes: hxcc reads win02-a", loads && tools && hx && hx->branch && !strcmp(hx->branch, "dev") },
    };
    if (!loads) printf("     %s\n", err);
    if (loads) nodeconf_free(&st);
    free(shared);
    free(inst);
    int fails = 0;
    for (size_t i = 0; i < sizeof checks / sizeof checks[0]; i++) {
        printf("%s %s\n", checks[i].ok ? "ok  " : "FAIL", checks[i].what);
        fails += !checks[i].ok;
    }
    return fails;
}

static int selftest(const char *shot) {
    static char script[8192];
    snprintf(script, sizeof script,
             "# hxui 2\n"
             "2 down /root/treecard/tree#node.linux03 0.5 0.5 1\n"     /* the machine that asked to enroll */
             "3 up /root/treecard/tree#node.linux03 0.5 0.5 1\n"
             "5 down /root/treecard/approve 0.5 0.5 1\n"
             "6 up /root/treecard/approve 0.5 0.5 1\n"
             "8 down /root/treecard/tree#node.win02-b 0.5 0.5 1\n"     /* drain one of win02's two nodes */
             "9 up /root/treecard/tree#node.win02-b 0.5 0.5 1\n"
             "11 down /root/treecard/drain 0.5 0.5 1\n"
             "12 up /root/treecard/drain 0.5 0.5 1\n"
             "14 down /root/schedcard/sched#run.hxide 0.5 0.5 1\n"     /* run hxide now... */
             "15 up /root/schedcard/sched#run.hxide 0.5 0.5 1\n"
             "17 down /root/jobscard/jobs#cancel.hxide 0.5 0.5 1\n"    /* ...and think better of one stage */
             "18 up /root/jobscard/jobs#cancel.hxide 0.5 0.5 1\n"
             "20 down /root/schedcard/sched#toggle.1 0.5 0.5 1\n"      /* microgarbage's nightly off */
             "21 up /root/schedcard/sched#toggle.1 0.5 0.5 1\n"
             "23 down /root/schedcard/field 0.5 0.5 1\n"
             "24 up /root/schedcard/field 0.5 0.5 1\n");
    script_text(script, sizeof script, 26, "hxql nightly 03:30");
    size_t len = strlen(script);
    snprintf(script + len, sizeof script - len,
             "28 key down 13 0 0 0\n"                              /* Enter adds it */
             "30 down /root/treecard/tree#node.ci-root 0.5 0.5 1\n"     /* the root: nothing to remove */
             "31 up /root/treecard/tree#node.ci-root 0.5 0.5 1\n"
             "33 down /root/treecard/remove 0.5 0.5 1\n"                /* grayed: no click */
             "34 up /root/treecard/remove 0.5 0.5 1\n");
    int nsched = V()->nsched;
    int bad = hxu_replay(ui, script);
    for (int i = 0; i < 120 && hxu_replaying(ui); i++) run_frames(1, 100);
    run_frames(10, 100);

    const hxcc_node *l3 = NULL, *w2 = NULL;
    for (int i = 0; i < V()->nnodes; i++) {
        if (!strcmp(V()->nodes[i].name, "linux03")) l3 = &V()->nodes[i];
        if (!strcmp(V()->nodes[i].name, "win02-b")) w2 = &V()->nodes[i];
    }
    int cancelled = 0, manual = 0;
    for (int i = 0; i < V()->njobs; i++) {
        const hxcc_job *j = &V()->jobs[i];
        if (strcmp(j->project, "hxide") || j->trigger != HXCC_TRIG_MANUAL) continue;
        manual++;
        cancelled += j->state == HXCC_JOB_CANCELLED;
    }
    const hxcc_schedule *last = &V()->sched[V()->nsched - 1];
    struct { const char *what; int ok; } checks[] = {
        { "script parsed", bad == 0 },
        { "every spot found", hxu_replay_missed(ui) == 0 },
        { "linux03 enrolled", l3 && l3->state == HXCC_NODE_ONLINE },
        { "win02-b draining", w2 && w2->state == HXCC_NODE_DRAINING },
        { "hxide run now: one job a stage", manual == 2 },
        { "one hxide job cancelled", cancelled == 1 },
        { "microgarbage nightly off", !V()->sched[1].enabled && V()->sched[0].enabled },
        { "schedule added", V()->nsched == nsched + 1 && !strcmp(last->project, "hxql") &&
                            last->kind == HXCC_SCHED_NIGHTLY && last->arg == 3 * 60 + 30 },
        { "field cleared", fld.len == 0 },
        { "root still there, remove grayed", node_by_id(0) && (hxu_state(b_remove) & HXU_GRAYED) },
    };
    int fails = 0;
    for (size_t i = 0; i < sizeof checks / sizeof checks[0]; i++) {
        printf("%s %s\n", checks[i].ok ? "ok  " : "FAIL", checks[i].what);
        fails += !checks[i].ok;
    }
    fails += selftest_nodes();
    printf("selftest: %s\n", fails ? "FAILED" : "ok");
    if (shot) write_shot(shot);
    return fails != 0;
}

int main(int argc, char **argv) {
    const char *shot_path = NULL, *test_shot = NULL, *nodes_dir = getenv("HXCC_DIR");
    int test = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--shot") && i + 1 < argc) shot_path = argv[++i];
        else if (!strcmp(argv[i], "--selftest")) { test = 1; if (i + 1 < argc && argv[i + 1][0] != '-') test_shot = argv[++i]; }
        else if (!strcmp(argv[i], "--dir") && i + 1 < argc) nodes_dir = argv[++i];
        else { fprintf(stderr, "usage: panel [--dir DIR] [--shot out.ppm | --selftest [out.ppm]]\n"); return 2; }
    }
    int shot = shot_path != NULL;
    char *test_dir = NULL;
    if (test) {                                      /* an hxcc folder of its own, beside the screenshot or the panel */
        char *parent = hx_path_parent(test_shot ? test_shot : argv[0]);
        test_dir = hx_path_join(*parent ? parent : ".", "selftest-nodes");
        free(parent);
        if (selftest_nodes_make(test_dir)) { fprintf(stderr, "cannot write %s\n", test_dir); return 1; }
        nodes_dir = test_dir;
    }
    if (nodes_dir && *nodes_dir) nf_ok = nfedit_open(&nf, nodes_dir, nf_why, sizeof nf_why) == 0;
    else snprintf(nf_why, sizeof nf_why, "%s", "");
    /* tests start at a fixed time so the simulation is the same every run */
    int64_t now = shot || test ? (int64_t)1798120800 * 1000 /* 2026-12-24 14:00 UTC */ : (int64_t)time(NULL) * 1000;
    link_ = hxcc_sim_open(42, now);
    ui = hxu_open(&(hxu_desc){ .title = "hxcc command panel", .width = HXU_DP(1280), .height = HXU_DP(860),
                               .background = BG, .dpi = shot || test ? 96.0f : 0.0f });
    if (!ui || !link_) { fprintf(stderr, "no display\n"); return 1; }
    EV_CLICK = hxu_event_id(ui, "button.click");
    static const char *sans_paths[] = { "C:/Windows/Fonts/segoeui.ttf", "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
                                        "/usr/share/fonts/TTF/DejaVuSans.ttf", "/System/Library/Fonts/Supplemental/Arial.ttf" };
    static const char *mono_paths[] = { "C:/Windows/Fonts/consola.ttf", "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf",
                                        "/usr/share/fonts/TTF/DejaVuSansMono.ttf" };
    sans = load_font("HXCC_FONT", sans_paths, 4);
    mono = load_font("HXCC_MONO", mono_paths, 3);
    if (!sans) fprintf(stderr, "no font found: no text; set HXCC_FONT\n");
    build();
    hxu_replay_spots(ui, spot, NULL);

    int code = 0;
    if (shot || test) {
        fake_mono = 0;
        run_frames(4, 100);
        if (shot) code = write_shot(shot_path) ? 1 : 0;
        else code = selftest(test_shot);
    } else {
        tick();
        hxu_wake_at(ui, hxu_time_us(ui) + 250000);
        code = hxu_run(ui);
    }
    hxu_close(ui);
    link_->close(link_);
    if (nf_ok) nfedit_close(&nf);
    free(test_dir);
    return code;
}
