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
 *    panel                   the window
 *    panel --shot out.ppm    draw once, save a screenshot, exit
 *    panel --selftest [ppm]  click through a script, check what it did
 *
 *  Keys: Ctrl+Q quits. Fonts: DejaVu Sans and Sans Mono (Segoe UI and
 *  Consolas on Windows), or HXCC_FONT and HXCC_MONO.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#include "hxui.h"
#include "client.h"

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

static int sel_node = -1, sel_job = -1;
static int scroll_tree, scroll_sched, scroll_jobs;
static int hover_tree = -1, hover_sched = -1, hover_jobs = -1;

static char toast[128];
static int toast_bad;
static int64_t toast_until;

enum { B_APPROVE = 1, B_DRAIN, B_RESUME, B_REMOVE, B_ADD };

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
    char tmp[96];
    snprintf(tmp, sizeof tmp, "root %s", V()->root);
    x += text(c, sans, HXU_DP(13), x, base, tmp, 0, TEXT) + HXU_DP(10);
    hxu_unit cw = text_w(sans, HXU_DP(11), V()->link, -1) + HXU_DP(20);
    chip(c, (hxu_rect){ x, b.h / 2 - HXU_DP(10), cw, HXU_DP(20) }, V()->link,
         strcmp(V()->link, "simulated") ? GREEN : YELLOW);
    x += cw + HXU_DP(20);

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
    } else {
        snprintf(tmp, sizeof tmp, broken == 1 ? "1 project broken" : "%d projects broken", broken);
        if (broken) text(c, sans, HXU_DP(13), x, base, tmp, cr - x, RED);
        else text(c, sans, HXU_DP(13), x, base, "everything green", cr - x, GREEN);
    }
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
    static button all[8];                            /* the panel has five; they live as long as it does */
    static int n;
    button *b = &all[n++ % 8];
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

/* ---- the field for a new schedule ---------------------------------------------- */
typedef struct { char text[64]; int len, caret; } field;
static field fld;
#define FIELD_HINT "project  commit main | nightly 03:30 | every 2h"

static void draw_field(hxu_surface *s, hxu_canvas *c) {
    hxu_rect r = hxu_bounds(s);
    int focused = hxu_focused(ui) == s;
    hxu_fill(c, r, HXU_DP(6), HXU_RGB(22, 24, 30));
    hxu_stroke(c, r, HXU_DP(6), HXU_DP(focused ? 2 : 1), focused ? ACCENT : LINE);
    if (!sans) return;
    hxu_unit base = mid(sans, HXU_DP(13), 0, r.h);
    if (!fld.len && !focused) { text(c, sans, HXU_DP(13), HXU_DP(10), base, FIELD_HINT, r.w - HXU_DP(20), DIM); return; }
    hxu_draw_text(c, sans, HXU_DP(13), HXU_DP(10), base, fld.text, fld.len, TEXT);
    if (focused) {
        hxu_unit cx = HXU_DP(10) + text_w(sans, HXU_DP(13), fld.text, fld.caret);
        hxu_fill(c, (hxu_rect){ cx, HXU_DP(7), HXU_DP(2), r.h - HXU_DP(14) }, 0, ACCENT);
    }
}

static int utf8_back(const char *t, int i) { do i--; while (i > 0 && (t[i] & 0xC0) == 0x80); return i < 0 ? 0 : i; }
static int utf8_fwd(const char *t, int n, int i) { do i++; while (i < n && (t[i] & 0xC0) == 0x80); return i > n ? n : i; }

static void add_schedule(void) {
    if (!fld.len) { say(1, "%s", "write a schedule: " FIELD_HINT); return; }
    char msg[96];
    snprintf(msg, sizeof msg, "added: %s", fld.text);
    if (send(HXCC_CMD_SCHED_ADD, 0, 0, fld.text, msg) == 0) { fld.len = fld.caret = 0; fld.text[0] = 0; }
    hxu_invalidate(field_s);
}

static int on_field(hxu_surface *s, hxu_event *e) {
    if (e->phase != HXU_PHASE_TARGET) return 0;
    switch (e->type) {
    case HXU_EV_FOCUS: case HXU_EV_BLUR: hxu_invalidate(s); return 0;
    case HXU_EV_POINTER_DOWN:
        if (sans) fld.caret = hxu_text_index(sans, HXU_DP(13), fld.text, fld.len, ((hxu_pointer *)e->data)->x - HXU_DP(10));
        hxu_invalidate(s);
        return 1;
    case HXU_EV_TEXT: {
        const char *t = ((hxu_text *)e->data)->utf8;
        int n = (int)strlen(t);
        if (fld.len + n >= (int)sizeof fld.text) return 1;
        memmove(fld.text + fld.caret + n, fld.text + fld.caret, (size_t)(fld.len - fld.caret));
        memcpy(fld.text + fld.caret, t, (size_t)n);
        fld.len += n; fld.caret += n; fld.text[fld.len] = 0;
        hxu_invalidate(s);
        return 1;
    }
    case HXU_EV_KEY_DOWN: {
        hxu_key *k = e->data;
        int c = fld.caret;
        if (k->mods & HXU_MOD_CTRL) return 0;        /* shortcuts go on to the root */
        switch (k->key) {
        case HXU_KEY_LEFT: fld.caret = utf8_back(fld.text, c); break;
        case HXU_KEY_RIGHT: fld.caret = utf8_fwd(fld.text, fld.len, c); break;
        case HXU_KEY_HOME: fld.caret = 0; break;
        case HXU_KEY_END: fld.caret = fld.len; break;
        case HXU_KEY_BACKSPACE: case HXU_KEY_DELETE: {
            int a = k->key == HXU_KEY_BACKSPACE ? utf8_back(fld.text, c) : c;
            int b = k->key == HXU_KEY_BACKSPACE ? c : utf8_fwd(fld.text, fld.len, c);
            if (b > a) { memmove(fld.text + a, fld.text + b, (size_t)(fld.len - b + 1)); fld.len -= b - a; fld.caret = a; }
            break;
        }
        case HXU_KEY_ENTER: add_schedule(); break;
        case HXU_KEY_ESCAPE: hxu_focus(NULL); break;
        }
        hxu_invalidate(s);
        return 1;
    }
    }
    return 0;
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
                                                     .draw = draw_header });

    /* left: the tree, its buttons under it */
    hxu_surface *tc = card_new(R, "treecard", draw_tree_card, (hxu_anchor){ 0, 0, 0, 65536 }, G, TOP + G, LEFT, -G);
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
    hxu_surface *sc = card_new(R, "schedcard", draw_sched_card, HXU_STRETCH_H(0), LEFT + G, TOP + G, -G, TOP + G + SCHED_H);
    sched = list_new(sc, "sched", draw_sched, on_sched, HXU_DP(40), HXU_DP(-54));
    field_s = hxu_surface_new(sc, &(hxu_surface_desc){ .name = "field", .anchor = { 0, 65536, 65536, 65536 },
        .l = HXU_DP(12), .t = HXU_DP(-44), .r = HXU_DP(-140), .b = HXU_DP(-12), .draw = draw_field, .on = on_field,
        .flags = HXU_FOCUSABLE });
    make_button(sc, "add", "Add schedule", B_ADD, ACCENT, HXU_PIN(1, 1), HXU_DP(-128), HXU_DP(-44), HXU_DP(-12), HXU_DP(-12));

    hxu_surface *jc = card_new(R, "jobscard", draw_jobs_card, HXU_STRETCH, LEFT + G, TOP + G + SCHED_H + G, -G, -(G + LOG_H + G));
    jobs = list_new(jc, "jobs", draw_jobs, on_jobs, HXU_DP(40), HXU_DP(-8));

    hxu_surface *lc = card_new(R, "logcard", draw_log_card, HXU_STRETCH_H(1), LEFT + G, -(G + LOG_H), -G, -G);
    logv = list_new(lc, "log", draw_log, NULL, HXU_DP(40), HXU_DP(-8));
    refresh_actions();
}

/* ---- replay spots: rows and the buttons in them, by name ----------------------------
 *   /treecard/tree#node.NAME       a node's row
 *   /schedcard/sched#toggle.N      the Nth schedule's switch (also run.N, delete.N)
 *   /schedcard/sched#run.PROJECT   the first schedule of PROJECT's Run now
 *   /jobscard/jobs#cancel.PROJECT  the Cancel of PROJECT's newest live job (also job.PROJECT) */
static int spot(hxu_surface *s, const char *name, hxu_rect *r, void *ctx) {
    (void)ctx;
    const char *dot = strchr(name, '.');
    if (!dot) return -1;
    const char *arg = dot + 1;
    size_t kn = (size_t)(dot - name);
    hxu_unit w = hxu_bounds(s).w;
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

static int selftest(const char *shot) {
    static char script[8192];
    snprintf(script, sizeof script,
             "# hxui 2\n"
             "2 down /treecard/tree#node.linux03 0.5 0.5 1\n"     /* the machine that asked to enroll */
             "3 up /treecard/tree#node.linux03 0.5 0.5 1\n"
             "5 down /treecard/approve 0.5 0.5 1\n"
             "6 up /treecard/approve 0.5 0.5 1\n"
             "8 down /treecard/tree#node.win02-b 0.5 0.5 1\n"     /* drain one of win02's two instances */
             "9 up /treecard/tree#node.win02-b 0.5 0.5 1\n"
             "11 down /treecard/drain 0.5 0.5 1\n"
             "12 up /treecard/drain 0.5 0.5 1\n"
             "14 down /schedcard/sched#run.hxide 0.5 0.5 1\n"     /* run hxide now... */
             "15 up /schedcard/sched#run.hxide 0.5 0.5 1\n"
             "17 down /jobscard/jobs#cancel.hxide 0.5 0.5 1\n"    /* ...and think better of one stage */
             "18 up /jobscard/jobs#cancel.hxide 0.5 0.5 1\n"
             "20 down /schedcard/sched#toggle.1 0.5 0.5 1\n"      /* microgarbage's nightly off */
             "21 up /schedcard/sched#toggle.1 0.5 0.5 1\n"
             "23 down /schedcard/field 0.5 0.5 1\n"
             "24 up /schedcard/field 0.5 0.5 1\n");
    script_text(script, sizeof script, 26, "hxql nightly 03:30");
    size_t len = strlen(script);
    snprintf(script + len, sizeof script - len,
             "28 key down 13 0 0 0\n"                              /* Enter adds it */
             "30 down /treecard/tree#node.ci-root 0.5 0.5 1\n"     /* the root: nothing to remove */
             "31 up /treecard/tree#node.ci-root 0.5 0.5 1\n"
             "33 down /treecard/remove 0.5 0.5 1\n"                /* grayed: no click */
             "34 up /treecard/remove 0.5 0.5 1\n");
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
    printf("selftest: %s\n", fails ? "FAILED" : "ok");
    if (shot) write_shot(shot);
    return fails != 0;
}

int main(int argc, char **argv) {
    int shot = argc > 2 && !strcmp(argv[1], "--shot"), test = argc > 1 && !strcmp(argv[1], "--selftest");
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
        if (shot) code = write_shot(argv[2]) ? 1 : 0;
        else code = selftest(argc > 2 ? argv[2] : NULL);
    } else {
        tick();
        hxu_wake_at(ui, hxu_time_us(ui) + 250000);
        code = hxu_run(ui);
    }
    hxu_close(ui);
    link_->close(link_);
    return code;
}
