// ======================================================================================================
// DOWNLOAD MODE (Y while something downloads)
// A calm view of the downloads that costs the console very little to draw: flat backgrounds,
// no 3D, no particles or artwork, and new frames only about 15 times a second (every frame
// while the stylus or a button is in use). The time the interface gives back goes to the
// download. The lid can also be closed: then nothing is drawn at all.
// ======================================================================================================
#ifndef DLMODE_GAIN_PCT
// Old 3DS, Celeste from Catbox, forge.test store bench (tools/forge-test/store-bench.sh):
// interface drawn 332-454 KB/s (about 400), download mode 466-540, lid closed 480-521.
#define DLMODE_GAIN_PCT "30"
#endif
#define DLM_WINDOW 1    // seconds per speed average (the big number and each bar)
#define DLM_ETA_EVERY 5 // seconds between updates of the time left
#define DLM_HIST 60     // bars: the last minute
static bool dlm_on;
static float dlm_t, dlm_scroll;
static int dlm_frame;
static float dlm_hist[DLM_HIST];  // one average per DLM_WINDOW seconds, newest last
static int dlm_hist_n;
static float dlm_last_input;
static float dlm_bar;       // progress as drawn: eases toward the real value
static Sheet dlm_badges;    // romfs:/gfx/badges-lg.ftx: A, B, X, Y at 18 px

#ifdef FT_RUN
Job *install_bench_job(void);
#endif
static Job *dlm_job(void) {
    Job *j = dl_active();
#ifdef FT_RUN
    if (!j) j = install_bench_job();
#endif
    return j;
}
static void dlmode_enter(void) {
    if (dlm_on) return;
    dlm_on = true;
    dlm_t = dlm_last_input = NOW;
    dlm_scroll = 0;  // the speed history is kept from before the mode opened
    Job *j = dlm_job();
    dlm_bar = j ? clampf(job_progress(j), 0, 1) : 0;
    if (dlm_badges.state == SHEET_EMPTY) sheet_load_now(&dlm_badges, "romfs:/gfx/badges-lg.ftx");
    gfxSet3D(false);  // one image for the top screen instead of two
    fx_set(NULL);
    dl_build();
    sfx("open");
}
static void dlmode_exit(void) {
    if (!dlm_on) return;
    dlm_on = false;
    gfxSet3D(true);
    if (scene == SC_INSTALL && ij && ij->state <= JOB_RUNNING) fx_set("embers");
    sfx("back");
}
// Downloading with nobody using the console: after DLM_AUTO_AFTER seconds the mode opens on
// its own (any button or touch restarts the count, so it never interrupts browsing).
#define DLM_AUTO_AFTER 60
static float dlm_idle_t, dlm_busy_t = -1;

// Speed bookkeeping for the running download, also while the mode is closed:
//  - the big number and each bar: the average of DLM_WINDOW seconds (calm, no jitter);
//  - the time left: the average since the download started (it settles as time passes),
//    worked out again every DLM_ETA_EVERY seconds.
static Job *dlm_tracked;
static u64 dlm_tracked_serial, dlm_track_b0, dlm_win_b;
static float dlm_track_t0, dlm_win_t, dlm_rate = -1, dlm_eta = -1, dlm_eta_t = -1;
static void dlm_track(void) {
    Job *j = dlm_job();
    if (!j || j->state != JOB_RUNNING || j->uninstall) { dlm_tracked = NULL; return; }
    u64 b = j->done_bytes;
    if (j != dlm_tracked || j->serial != dlm_tracked_serial || b < dlm_win_b) {  // a new download
        dlm_tracked = j;
        dlm_tracked_serial = j->serial;
        dlm_track_t0 = dlm_win_t = NOW;
        dlm_track_b0 = dlm_win_b = b;
        dlm_rate = dlm_eta = dlm_eta_t = -1;
        dlm_hist_n = 0;
        return;
    }
    // Connecting (DNS, TLS) is not part of the speed: the clocks start with the first byte.
    if (b == dlm_track_b0) { dlm_track_t0 = dlm_win_t = NOW; return; }
    if (NOW - dlm_win_t < DLM_WINDOW) return;
    dlm_rate = (b - dlm_win_b) / (NOW - dlm_win_t);
    if (dlm_hist_n == DLM_HIST) { memmove(dlm_hist, dlm_hist + 1, sizeof dlm_hist - sizeof *dlm_hist); dlm_hist_n--; }
    dlm_hist[dlm_hist_n++] = dlm_rate;
    dlm_win_t = NOW;
    dlm_win_b = b;
}
/** Speed shown: the last DLM_WINDOW-second average (the store's own until the first one). */
static float dlm_shown_speed(Job *j) { return dlm_tracked == j && dlm_rate >= 0 ? dlm_rate : j->speed; }
/** For the time left: the average since the download started. */
static float dlm_avg_speed(Job *j) {
    float secs = NOW - dlm_track_t0;
    if (dlm_tracked != j || secs < DLM_WINDOW || j->done_bytes <= dlm_track_b0) return dlm_shown_speed(j);
    return (j->done_bytes - dlm_track_b0) / secs;
}
/** Seconds left, held for DLM_ETA_EVERY seconds at a time; negative while unknown. */
static float dlm_eta_secs(Job *j) {
    if (j->unknown_size || j->total_bytes <= j->done_bytes) return -1;
    if (dlm_tracked != j) {  // not tracked (no running download): the store's own speed
        return j->speed > 1 ? (j->total_bytes - j->done_bytes) / j->speed : -1;
    }
    if (NOW - dlm_track_t0 < DLM_WINDOW || j->done_bytes <= dlm_track_b0) return -1;  // no average yet
    if (dlm_eta < 0 || NOW - dlm_eta_t >= DLM_ETA_EVERY) {
        float avg = dlm_avg_speed(j);
        dlm_eta = avg > 1 ? (j->total_bytes - j->done_bytes) / avg : -1;
        dlm_eta_t = NOW;
    }
    return dlm_eta;
}

static void dlmode_auto(void) {
    dlm_track();
    if (IN.down || IN.held || IN.touching) dlm_idle_t = NOW;
    Job *j = dl_active();
    bool downloading = j && j->state == JOB_RUNNING && !j->uninstall;
    if (!downloading) { dlm_busy_t = -1; return; }
    if (dlm_busy_t < 0) dlm_busy_t = NOW;
    if (!dlm_on && scene != SC_INTRO && !video_active() && NOW - dlm_busy_t >= DLM_AUTO_AFTER && NOW - dlm_idle_t >= DLM_AUTO_AFTER)
        dlmode_enter();
}
bool scenes_download_mode(void) { return dlm_on; }
void scenes_download_mode_open(void) { dlmode_enter(); }
/** Download mode draws a new frame only when something can have changed. */
bool scenes_download_mode_frame_due(void) {
    if (!dlm_on) return true;
    dlm_frame++;
    if (IN.held || IN.touching || IN.down) dlm_last_input = NOW;
    if (NOW - dlm_t < .7f || NOW - dlm_last_input < .5f) return true;  // entering, or in use
    return dlm_frame % 4 == 0;
}

static void dlmode_update(void) {
    dl_build();
    Job *j = dlm_job();
    float target = j ? clampf(job_progress(j), 0, 1) : dlm_bar;
    dlm_bar = target < dlm_bar ? target : dlm_bar + (target - dlm_bar) * (1 - powf(.02f, DT));
    if ((IN.down & (KEY_B | KEY_Y)) || hit(6, 202, 150, 34)) { dlmode_exit(); return; }
    float list_h = dl_n * 42.0f, view = 158;
    if (IN.repeat & (KEY_UP | KEY_DOWN)) dlm_scroll += IN.repeat & KEY_DOWN ? 42 : -42;
    if (IN.touching && !IN.touch_down && IN.start_y >= 36 && IN.start_y < 198) dlm_scroll += IN.last_y - IN.ty;
    dlm_scroll = clampf(dlm_scroll, 0, fmaxf(0, list_h - view));
    if ((IN.down & KEY_X) || hit(164, 202, 150, 34)) {  // cancel the running download, as elsewhere
        if (j && j == dl_active()) install_cancel(j);
    }
}

// A number with a small unit after it, sharing its baseline: "523 KB/s", "60 %".
static float dlm_value_w(const char *num, const char *unit) {
    return text_ex_w(num, 40, 800, FONT_BRAND, -1) + (unit[0] ? 5 + text_style_w(unit, 13, 700, 0) : 0);
}
static void dlm_value(const char *num, const char *unit, float x, float y, float a) {
    text_ex(num, x, y, 40, 800, FONT_BRAND, -1, C(0xffffff, a), AL_LEFT);
    if (!unit[0]) return;
    float base = y + text_base(40, 800, FONT_BRAND);
    text_style(unit, x + text_ex_w(num, 40, 800, FONT_BRAND, -1) + 5, base - text_base(13, 700, 0), 13, 700, 0, C(FORGE, a), AL_LEFT);
}

static void dlmode_top(void) {
    const float a = ease_out(span(NOW, dlm_t, .35f));
    rect(0, 0, TOP_W, SCR_H, C(0x000000, 1));  // plain black
    Job *j = dlm_job();
    text_caps(T("dlmode.title"), 18, 14, 9, 1.6f, C(FORGE, .95f * a), AL_LEFT);
    int queued = 0;
    for (int i = 0; i < dl_job_count(); i++) if (dl_job_at(i)->state == JOB_QUEUED) queued++;
    if (queued) {
        char q[48], n[12];
        snprintf(n, sizeof n, "%d", queued);
        tvars(q, sizeof q, T("dlmode.queued"), "n", n, NULL, NULL);
        text_style(q, 382, 12, 10, 800, 0, C(0xffffff, .55f * a), AL_RIGHT);
    }
    if (!j) {
        bool any_done = false;
        for (int i = 0; i < dl_job_count(); i++) if (dl_job_at(i)->state == JOB_DONE) any_done = true;
        draw_icon(any_done ? "check" : "download", 200, 98, 26, C(any_done ? 0x8fdcc0 : 0xffffff, .85f * a));
        text_style(T(any_done ? "dlmode.allDone" : "dlmode.idle"), 200, 124, 14, 800, 0, C(0xffffff, a), AL_CENTER);
        text_style(T("dlmode.backHint"), 200, 146, 10, 400, 0, C(0xffffff, .5f * a), AL_CENTER);
        return;
    }
    App *ap = j->app;
    // Speed of the last minute, one column per second, behind the numbers.
    float peak = 1;
    for (int i = 0; i < dlm_hist_n; i++) peak = fmaxf(peak, dlm_hist[i]);
    for (int i = 0; i < dlm_hist_n; i++) {
        float h = roundf(56 * dlm_hist[i] / peak), x = 382 - (dlm_hist_n - i) * 6;
        if (h >= 1) rrect(x, 148 - h, 4, h, 2, C(FORGE, (.10f + .22f * i / (float)DLM_HIST) * a));
    }
    // Icon, name and what is happening now.
    if (ap) framed_icon(ap, 40, 56, 40, 1, 2, C(0xffffff, .95f * a), a);
    else {
        rrect(18, 34, 44, 44, 11, C(0xffffff, .95f * a));
        draw_icon("layers", 40, 56, 20, C(FORGE, a));
    }
    const char *title = ap ? ap->title : j->steps[0].label;
    text_fit_style(title, 74, 38, 15, 800, 308, C(0xffffff, a));
    text_fit_style(job_activity(j), 74, 60, 10, 400, 308, C(0xffffff, .6f * a));
    // Speed on the left, percentage on the right, the same size.
    char rate[24], num[24] = "—", unit[12] = "";
    bool moving = j->state == JOB_RUNNING && j->speed > 1;
    if (moving) {
        fmt_size(rate, sizeof rate, dlm_shown_speed(j));
        char *sp = strchr(rate, ' ');
        if (sp) { *sp = 0; snprintf(unit, sizeof unit, "%s/s", sp + 1); }
        snprintf(num, sizeof num, "%s", rate);
    }
    const float vy = 92;
    dlm_value(num, unit, 18, vy, a);
    char pct[16] = "…";
    int percent = job_percent(j);
    if (percent >= 0) snprintf(pct, sizeof pct, "%d", percent);
    dlm_value(pct, percent >= 0 ? "%" : "", 382 - dlm_value_w(pct, percent >= 0 ? "%" : ""), vy, a);
    // Progress bar: it follows the real progress smoothly, never backwards past it.
    const float bw = 364;
    rrect(18, 158, bw, 8, 4, C(0xffffff, .10f * a));
    if (dlm_bar > 0) rrect_hgrad(18, 158, roundf(fmaxf(8, bw * dlm_bar)), 8, 4, C(FORGE2, a), C(FORGE, a));
    char done[24], total[24], bytes[64], left[32] = "";
    fmt_size(done, sizeof done, (double)j->done_bytes);
    fmt_size(total, sizeof total, (double)j->total_bytes);
    if (j->unknown_size) snprintf(bytes, sizeof bytes, "%s", done);
    else snprintf(bytes, sizeof bytes, "%s / %s", done, total);
    text_style(bytes, 18, 174, 10, 800, 0, C(0xffffff, .7f * a), AL_LEFT);
    float eta = moving ? dlm_eta_secs(j) : -1;
    if (eta > 0) fmt_eta(left, sizeof left, eta);
    if (left[0]) text_style(left, 382, 174, 10, 800, 0, C(0xffffff, .7f * a), AL_RIGHT);
    // The lid tip, centred in the band under the divider.
    const float band = 192, lid_h = text_wrap_h_style(T("dlmode.lid"), 10, 800, 344);
    const float ly = roundf(band + (SCR_H - band - lid_h) / 2);
    rect(18, band, 364, 1, C(0xffffff, .07f * a));
    draw_icon("moon", 25, ly + roundf(line_h(10) / 2), 12, C(FORGE, .9f * a));
    text_wrap_style(T("dlmode.lid"), 38, ly, 10, 800, C(0xffffff, .62f * a), 344);
}

// Buttons in the mode's own dark style, whatever the store theme is, with the large badges.
static void dlm_button(float x, float y, float w, float h, const char *label, int badge, u32 tint, float fill, float a) {
    rrect(x, y, w, h, 10, C(tint, fill * a));
    rrect_outline(x, y, w, h, 10, 1, C(tint, .24f * a));
    float tw = text_style_w(label, 12, 700, 0), bx = roundf(x + w / 2 - (tw + 26) / 2), cy = y + h / 2;
    if (sheet_ok(&dlm_badges)) draw_img(sheet_img(&dlm_badges, badge), bx, roundf(cy - 9), 1, 1, a);
    text_style(label, bx + 26, roundf(text_ink_top(label, cy, 12, 700, 0)), 12, 700, 0, C(tint, a), AL_LEFT);
}

static void dlmode_bottom(void) {
    const float a = ease_out(span(NOW, dlm_t, .35f));
    rect(0, 0, BOT_W, SCR_H, C(0x000000, 1));
    text_style(T("dlmode.queue"), 14, 12, 12, 800, 0, C(0xffffff, a), AL_LEFT);
    if (dl_n) { char n[12]; snprintf(n, sizeof n, "%d", dl_n); text_style(n, 306, 13, 10, 800, 0, C(0xffffff, .45f * a), AL_RIGHT); }
    rect(14, 33, 292, 1, C(0xffffff, .08f * a));
    scissor(BOT_W, 0, 38, BOT_W, 158);
    for (int i = 0, k = 0; i < dl_n; i++) {
        Job *j = dl_rows[i].job;
        if (!j) continue;
        float y = 40 + k++ * 42 - dlm_scroll;
        if (y + 38 < 38 || y > 196) continue;
        bool running = j->state == JOB_RUNNING;
        rrect(8, y, 304, 38, 9, C(0xffffff, (running ? .09f : .04f) * a));
        if (j->app) draw_app_icon(j->app, 28, y + 19, 20, a);
        text_fit_style(j->app ? j->app->title : "", 46, y + 5, 11, 700, 214, C(0xffffff, a));
        char sub[128];
        if (running) {
            int percent = job_percent(j);
            if (percent < 0) snprintf(sub, sizeof sub, "%s", job_activity(j));
            else snprintf(sub, sizeof sub, "%d %% · %s", percent, job_activity(j));
        } else if (j->state == JOB_QUEUED) {
            char total[24];
            fmt_size(total, sizeof total, (double)j->total_bytes);
            snprintf(sub, sizeof sub, "%s · %s", T("status.queued"), total);
        } else snprintf(sub, sizeof sub, "%s", job_label(j));
        text_fit_style(sub, 46, y + 21, 9, 600, 214, C(0xffffff, .55f * a));
        if (running) {
            ring(290, y + 19, 9, 3, 0, 6.283f, C(0xffffff, .12f * a));
            ring(290, y + 19, 9, 3, -M_PI / 2, -M_PI / 2 + 6.283f * fmaxf(.03f, job_progress(j)), C(FORGE, a));
        } else {
            bool good = j->state == JOB_DONE && !j->warnings, wait = j->state == JOB_QUEUED;
            draw_icon(wait ? "clock" : good ? "check" : j->state == JOB_DONE ? "warn" : "close", 290, y + 19, 12,
                      C(wait ? 0xffffff : good ? 0x8fdcc0 : j->state == JOB_DONE ? AMBER : DANGER, (wait ? .5f : 1) * a));
        }
    }
    scissor_off();
    if (!dl_n) text_style(T("dlmode.idle"), 160, 108, 11, 700, 0, C(0xffffff, .5f * a), AL_CENTER);
    dlm_button(6, 202, 150, 34, T("dlmode.back"), 1, 0xffffff, .10f, a);
    if (dl_active()) dlm_button(164, 202, 150, 34, T("action.cancel"), 2, 0xff7a6e, .14f, a);
}

/** The tip on the progress screens: "Y  Enable Download mode to increase speed". A 24 px strip with the 18 px
 *  badge 3 px from its top and bottom and the text's ink centred on the same line. */
static void dlmode_hint(float x, float y, float w, float a) {
    const float h = 24, cy = y + h / 2;
    if (dlm_badges.state == SHEET_EMPTY) sheet_load_now(&dlm_badges, "romfs:/gfx/badges-lg.ftx");
    rrect(x, y, w, h, 8, C(FORGE, .14f * a));
    rrect_outline(x, y, w, h, 8, 1, C(FORGE, .35f * a));
    if (sheet_ok(&dlm_badges)) draw_img(sheet_img(&dlm_badges, 3), roundf(x + 4), roundf(y + 3), 1, 1, a);
    char tip[160];
    tvars(tip, sizeof tip, T("dlmode.hint"), "pct", DLMODE_GAIN_PCT, NULL, NULL);
    text_fit_style(tip, roundf(x + 28), roundf(text_ink_top(tip, cy, 10, 800, 0)), 10, 800, w - 34, C(TH.ink, a));
}
