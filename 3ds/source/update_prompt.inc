// ======================================================================================================
// UPDATE NOTICE
// The store opens at once and checks GitHub in the background (store_update.c). When a newer
// store exists, a large notice covers the lower part of the bottom screen: "There is a new
// update", Update / Not now. Not now closes it for this session; the next launch checks and
// asks again. Settings → Check for updates runs the same check by hand.
// ======================================================================================================
static bool up_open, up_manual, up_fixture;
static float up_t;
static int up_focus = 1, up_seen = -1;

static void up_close(bool accept) {
    if (!up_fixture) store_update_decide(accept);
    up_open = up_fixture = false;
    sfx(accept ? "select" : "close");
}

/** Settings → Check for updates. */
static void update_check_now(void) {
    if (store_update_personal()) { toast(T("update.personal"), AMBER); return; }
    up_manual = true;
    if (store_update_state() == UPDATE_AVAILABLE) up_seen = -1;  // closed earlier: show it again
    store_update_check();
    toast(T("update.checking"), FORGE);
}

/** Opens the notice when an offer arrives; while it is open it takes the buttons and the
 *  touch screen. True: the input of this frame was used here. */
static bool update_prompt_update(void) {
    StoreUpdateState st = up_fixture ? UPDATE_AVAILABLE : store_update_state();
    if (up_manual && st != UPDATE_CHECKING) {  // the result of a check asked for in Settings
        up_manual = false;
        if (st == UPDATE_CURRENT) toast(T("update.current"), MINT);
        else if (st == UPDATE_OFFLINE) toast(T("update.offlineShort"), AMBER);
    }
    if (!up_open) {
        bool ready = st == UPDATE_AVAILABLE && scene != SC_INTRO && !trans_phase && !dlm_on && launch_t < 0;
        if (ready && (up_fixture || store_update_serial() != up_seen)) {
            up_open = true;
            up_t = NOW;
            up_focus = 1;
            up_seen = store_update_serial();
            sfx("open");
        }
        return false;
    }
    if (st != UPDATE_AVAILABLE) { up_open = false; return false; }
    if (NOW - up_t < .3f) return true;  // the notice is still arriving
    if (IN.down & (KEY_LEFT | KEY_RIGHT)) { up_focus = IN.down & KEY_RIGHT ? 1 : 0; sfx("move"); }
    if ((IN.down & KEY_B) || hit(20, 186, 134, 36)) up_close(false);
    else if (hit(166, 186, 134, 36) || ((IN.down & KEY_A) && up_focus == 1)) up_close(true);
    else if ((IN.down & KEY_A) && up_focus == 0) up_close(false);
    return true;
}

// A 36 px button with the large A/B badge, in the store's theme.
static void up_button(float x, float y, float w, float h, const char *label, int badge, bool primary, bool focus, float a) {
    rrect(x, y, w, h, 10, primary ? C(FORGE, a) : C(TH.surface2, a));
    if (!primary) rrect_outline(x, y, w, h, 10, 1, C(TH.line, TH.line_a * a));
    if (focus) rrect_outline(x - 2, y - 2, w + 4, h + 4, 12, 2, C(primary ? FORGE : TH.ink_soft, .55f * a));
    float tw = text_style_w(label, 12, 800, 0), bx = roundf(x + w / 2 - (tw + 26) / 2), cy = y + h / 2;
    if (sheet_ok(&dlm_badges)) draw_img(sheet_img(&dlm_badges, badge), bx, roundf(cy - 9), 1, 1, a);
    text_style(label, bx + 26, roundf(text_ink_top(label, cy, 12, 800, 0)), 12, 800, 0, C(primary ? 0xffffff : TH.ink, a), AL_LEFT);
}

static void update_prompt_draw(void) {
    if (!up_open) return;
    if (dlm_badges.state == SHEET_EMPTY) sheet_load_now(&dlm_badges, "romfs:/gfx/badges-lg.ftx");
    float k = ease_out(span(NOW, up_t, .35f)), a = k, oy = roundf((1 - k) * 40);
    rect(0, 0, BOT_W, SCR_H, C(0x000000, .42f * a));
    const float x = 10, y = 70 + oy, w = 300, h = 162;
    rrect(x, y + 2, w, h, 16, C(0x000000, .18f * a));
    rrect(x, y, w, h, 16, C(TH.surface, a));
    rrect_outline(x, y, w, h, 16, 1, C(FORGE, .45f * a));
    rrect_hgrad(x + 14, y + 16, 40, 40, 12, C(FORGE2, a), C(FORGE, a));
    draw_icon("download", x + 34, y + 36, 20, C(0xffffff, a));
    text_fit_style(T("update.newTitle"), x + 66, y + 16, 14, 800, w - 80, C(TH.ink, a));
    char body[160];
    tvars(body, sizeof body, T("update.newBody"), "v", up_fixture ? "1.7" : store_update_version(), NULL, NULL);
    text_wrap_style(body, x + 66, y + 38, 10, 400, C(TH.ink_soft, a), w - 80);
    text_wrap_style(T("update.newLater"), x + 14, y + 78, 10, 400, C(TH.ink_faint, a), w - 28);
    up_button(20, 186 + oy, 134, 36, T("update.no"), 1, false, up_focus == 0, a);
    up_button(166, 186 + oy, 134, 36, T("update.yes"), 0, true, up_focus == 1, a);
}
