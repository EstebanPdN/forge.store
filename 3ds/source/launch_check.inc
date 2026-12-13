// Both Open actions request new SD snapshots. An optimistic badge (scan pending)
// must never authorize a launch. No filesystem access in the draw path.
static struct {
    App *app;
    unsigned files, roms;
    bool cia, experimental, repair_only;
    json_t *missing;
    u64 repair;
} launch_check;

static void launch_request(App *app, bool repair_only) {
    if (install_active()) { toast(T("status.downloading"), AMBER); return; }
    bool cia = app_installed_cia(app);
    size_t i;
    json_t *req;
    json_array_foreach(json_object_get(app->j, "requires"), i, req) {
        if (!install_format_matches(req, cia)) continue;
        requirement_check_app = NULL;
        json_t *record = installed_record(app);
        const char *channel = json_string_value(json_object_get(record, "channel"));
        launch_check = (typeof(launch_check)){
            .app = app, .cia = cia, .repair_only = repair_only,
            .experimental = channel ? !strcmp(channel, "experimental") : json_is_true(json_object_get(record, "experimental")),
            .files = file_view_refresh(), .roms = rom_find_refresh()
        };
        return;
    }
    if (!repair_only) launch_verified(app);
}

static void launch_check_update(void) {
    App *app = launch_check.app;
    bool visible = (scene == SC_DETAIL && dapp == app) || (scene == SC_INSTALL && ij && ij->app == app);
    if (!visible || (IN.down & KEY_B) || hit(24, 161, launch_check.missing ? 128 : 272, 30)) {
        launch_check.app = NULL;
        sfx("back");
        return;
    }
    if (!launch_check.missing) {
        if (file_view_completed() < launch_check.files || rom_find_completed() < launch_check.roms ||
            !rom_find_settled() || forge_mode_state() == FORGE_CHECKING) return;
        size_t i;
        json_t *req;
        json_array_foreach(json_object_get(app->j, "requires"), i, req) {
            if (!install_format_matches(req, launch_check.cia)) continue;
            if (rom_find_ruled(req) ? rom_find_have(req) : requirement_view_has(req)) continue;
            if (!launch_check.missing) launch_check.missing = req;
            launch_check.repair |= install_repair_mask(app, launch_check.cia, req);
        }
        if (!launch_check.missing) {
            launch_check.app = NULL;
            if (launch_check.repair_only) toast(T("detail.found"), MINT);
            else launch_verified(app);
        } else sfx("move");
        return; // never use the original tap to authorize a download
    }
    if (!(IN.down & KEY_A) && !hit(160, 161, 136, 30)) return;
    launch_check.app = NULL;
    if (!launch_check.repair) { launch_request(app, launch_check.repair_only); return; }
    Job *job = install_repair(app, launch_check.cia, launch_check.experimental, launch_check.repair);
    if (!job) { sfx("error"); return; }
    retry_count = 0;
    sfx("download");
    open_install(job);
}

static void launch_check_draw(void) {
    json_t *req = launch_check.missing;
    rect(0, 0, 320, 240, C(0x0a1216, .53f));
    rrect(12, 37, 296, 166, 14, C(TH.surface, 1));
    rrect_outline(12, 37, 296, 166, 14, 1, C(TH.line, TH.line_a));
    if (!req) {
        ring(160, 79, 12, 3, NOW*5, NOW*5+4.8f, C(FORGE, 1));
        text(T("install.checkSD"), 160, 106, 12, C(TH.ink, 1), AL_CENTER);
    } else {
        draw_icon("warn", 33, 60, 15, C(AMBER, 1));
        text_fit_style(T("toast.needsFile"), 47, 52, 13, 800, 248, C(TH.ink, 1));
        text_fit_style(LJ(json_object_get(req, "label")), 25, 79, 11, 700, 270, C(TH.ink, 1));
        const char *path = json_string_value(json_object_get(req, "path"));
        char full[300];
        snprintf(full, sizeof full, "sdmc:%s", path ? path : "");
        text_fit(full, 25, 96, 10, 270, C(TH.ink_soft, 1));
        scissor(320, 24, 113, 272, 44);
        text_wrap(launch_check.repair ? T("native.restoreData") : LJ(json_object_get(req, "help")),
                  25, 115, 11, C(TH.ink, 1), 270);
        scissor_off();
        button(160, 161, 136, 30, T(launch_check.repair ? "action.download" : "native.recheck"),
               launch_check.repair ? "download" : "sd", "A", BTN_PRIMARY, 1);
    }
    button(24, 161, req ? 128 : 272, 30, T("action.cancel"), NULL, "B", BTN_GHOST, 1);
}
