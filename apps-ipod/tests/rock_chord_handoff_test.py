"""Regression test for raw-plugin to native chord handoff (Minesweeper Select+Menu quit)."""
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]


def extract_fn(source: str, signature: str) -> str:
    start = source.index(signature)
    brace = source.index("{", start)
    depth = 0
    for idx in range(brace, len(source)):
        ch = source[idx]
        if ch == "{":
            depth += 1
        elif ch == "}":
            depth -= 1
            if depth == 0:
                return source[start:idx + 1]
    raise RuntimeError(f"Unmatched braces for {signature}")


def extract_rock_compat_block(source: str) -> str:
    anchor = source.index("static action_last_t rock_action_last;")
    start = source.rindex("#ifdef ASTRAPOD_ROCK_COMPAT", 0, anchor)
    depth = 0
    for match in re.finditer(r"(?m)^#\s*(if|ifdef|ifndef|endif)\b.*$", source[start:]):
        directive = match.group(1)
        if directive in ("if", "ifdef", "ifndef"):
            depth += 1
        else:
            depth -= 1
            if depth == 0:
                return source[start:start + match.end()]
    raise RuntimeError("Unmatched #ifdef ASTRAPOD_ROCK_COMPAT block")


def build_source() -> str:
    shortcut_src = re.sub(
        r"^#include .*$",
        "",
        (ROOT / "apps-ipod/input/agents_shortcut.c").read_text(),
        flags=re.M,
    )
    button_chord_h = re.sub(
        r"^#include .*$",
        "",
        (ROOT / "firmware/export/button_chord.h").read_text(),
        flags=re.M,
    )
    action_src = (ROOT / "apps-ipod/input/action.c").read_text()
    display_src = (ROOT / "apps-ipod/plugins/rock_display.c").read_text()
    queue_src = (ROOT / "firmware/drivers/button_queue.c").read_text()

    action_parts = "\n\n".join([
        extract_fn(action_src, "static int wheel_cover_button("),
        extract_fn(action_src, "static long raw_ui_cancel("),
        extract_fn(action_src, "static int wheel_shortcut_button("),
        extract_fn(action_src, "static long raw_ui_filter("),
        extract_rock_compat_block(action_src),
        extract_fn(action_src, "void action_wait_for_release_preserve_queue("),
        extract_fn(action_src, "void action_handoff_enter("),
    ])

    display_parts = "\n\n".join([
        extract_fn(display_src, "bool rock_ui_raw("),
        extract_fn(display_src, "void rock_display_stop("),
        extract_fn(display_src, "struct rock_native_scope rock_display_native_begin("),
    ])

    clear_pressed = extract_fn(queue_src, "void button_clear_pressed(")

    return f"""
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define HAVE_USB_PODLINK
#define HAVE_WHEEL_WPS_CHORD
#define ASTRAPOD_ROCK_COMPAT
#define IPOD_ACCESSORY_PROTOCOL
#include "firmware/target/arm/ipod/button-target.h"
#undef IPOD_ACCESSORY_PROTOCOL

#define BUTTON_NONE 0
#define BUTTON_REL 0x02000000
#define BUTTON_REPEAT 0x04000000
#define BUTTON_MULTIMEDIA 0x10000000
#define BUTTON_REDRAW 0x20000000
#define SYS_EVENT 0x80000000u

{button_chord_h}
#include "apps-ipod/input/agents_shortcut.h"

enum {{
    ACTION_NONE = 0,
    ACTION_TREE_WPS = 10,
    ACTION_AGENTS_SWITCH = 11,
    ACTION_AGENTS_COVERS = 12,
    CONTEXT_STD = 0,
    SCREEN_MAIN = 0,
    Icon_NOICON = -1,
}};

enum current_activity {{
    ACTIVITY_MAINMENU = 0,
    ACTIVITY_PLUGINBROWSER,
    ACTIVITY_ARCADE,
    ACTIVITY_SPIKE,
    ACTIVITY_MUSICQUIZ,
    ACTIVITY_USBSCREEN,
    ACTIVITY_AGENTS,
    ACTIVITY_WPS,
    ACTIVITY_LYRICS,
}};

typedef uint16_t fb_data;
#define FRAMEBUFFER_SIZE 16

struct viewport {{ int dummy; }};
struct screen {{ struct viewport **current_viewport; }};
struct framebuffer {{ fb_data *fb_ptr; }};
struct ui_scene {{ int dummy; }};
struct rock_display_state {{
    struct viewport *viewport;
    struct viewport defaults;
    fb_data *backdrop;
    bool persistent;
    char title[8];
    int icon;
}};
struct rock_native_scope {{
    struct rock_display_state display;
    bool from_raw;
    unsigned previous_floor;
}};

typedef struct {{
    int action;
    long tick;
    int button;
    int context;
    intptr_t data;
    unsigned int backlight_mask;
    long bl_filter_tick;
    bool repeated;
    bool wait_for_release;
    int key_remap;
}} action_last_t;

static action_last_t action_last = {{ .button = BUTTON_REL }};
static struct agents_shortcut_state shortcut;
static struct agents_cover_chord_state cover_chord;
static bool ui_polling;
static unsigned int ui_thread = 1;
static int wheel_transport_pressed;
static enum current_activity current_activity = ACTIVITY_PLUGINBROWSER;
static int held_buttons;

static struct viewport default_vp;
static struct viewport *current_vp_ptr = &default_vp;
static struct screen screens[1] = {{ {{ &current_vp_ptr }} }};
static fb_data fb_buf[FRAMEBUFFER_SIZE / sizeof(fb_data)];
static fb_data saved_buf[FRAMEBUFFER_SIZE / sizeof(fb_data)];
static fb_data plugin_buf[FRAMEBUFFER_SIZE / sizeof(fb_data)];
static struct framebuffer lcd_framebuffer_default = {{ fb_buf }};
static struct rock_display_state caller;
static struct ui_scene app_scene;
static bool app_first_frame;
static fb_data *saved_pixels, *plugin_pixels;
static bool raw, status_update, flush_inhibited;
static unsigned theme_depth, theme_floor;

/* Simple ring queue matching firmware/drivers/button_queue.c + ui_filter. */
#define QCAP 64
struct qitem {{ long id; intptr_t data; }};
static struct qitem bq[QCAP];
static int qhead, qtail, qlen;
static intptr_t button_data;
static struct {{ int dummy; }} button_queue;
static void (*app_pop_hook)(void);

static int queue_count(void *q) {{ (void)q; return qlen; }}
static void button_queue_post(long id, intptr_t data)
{{
    assert(qlen < QCAP);
    bq[qtail].id = id;
    bq[qtail].data = data;
    qtail = (qtail + 1) % QCAP;
    qlen++;
}}
static void button_queue_clear(void) {{ qhead = qtail = qlen = 0; }}
static long raw_ui_filter(long button);
static long button_get(bool block)
{{
    (void)block;
    long id = BUTTON_NONE;
    if (qlen > 0)
    {{
        id = bq[qhead].id;
        button_data = bq[qhead].data;
        qhead = (qhead + 1) % QCAP;
        qlen--;
    }}
    return raw_ui_filter(id);
}}

/* Stubs for non-input dependencies of rock_display.c and action.c. */
static unsigned int thread_self(void) {{ return 1; }}
static int button_status(void) {{ return held_buttons; }}
static enum current_activity get_current_activity(void) {{ return current_activity; }}
static bool ui_wheel_navigation(void) {{ return true; }}
static bool podlink_host_connected(void) {{ return false; }}
static bool wheel_transport_keys(int button) {{ (void)button; return false; }}
static void ui_scene_snap_push(void) {{}}
static void cider_source_poll(void) {{}}
static void podlink_time_sync(void) {{}}
static void cider_play_status(void) {{}}
static struct viewport *lcd_init_viewport(struct viewport *vp) {{ (void)vp; return &default_vp; }}
static struct viewport *lcd_set_viewport(struct viewport *vp) {{ (void)vp; return &default_vp; }}
static void lcd_scroll_stop(void) {{}}
static void ui_scene_discard(struct ui_scene *s) {{ (void)s; }}
static void ui_scene_close_modal(struct ui_scene *s, bool back, const char *tag)
{{
    (void)s; (void)back; (void)tag;
    if (app_pop_hook)
        app_pop_hook();
}}
static void ui_scene_interrupt(void) {{}}
static void rock_theme_undo(int screen, bool force) {{ (void)screen; (void)force; theme_depth--; }}
static void viewportmanager_theme_undo(int screen, bool force) {{ (void)screen; (void)force; }}
static void viewportmanager_theme_enable(int screen, bool enable, struct viewport *vp)
{{ (void)screen; (void)enable; (void)vp; }}
static void save_display(struct rock_display_state *state) {{ memset(state, 0, sizeof(*state)); }}
static void restore_display(const struct rock_display_state *state) {{ (void)state; }}
static void lcd_set_backdrop(fb_data *b) {{ (void)b; }}
static void viewport_set_defaults(struct viewport *vp, int screen) {{ (void)vp; (void)screen; }}
static void sb_set_persistent_title(const void *t, int icon, int screen)
{{ (void)t; (void)icon; (void)screen; }}
static void ui_take_dirty(int screen) {{ (void)screen; }}
static void ui_retained_invalidate(void) {{}}
static void native_wps_invalidate(void) {{}}
static void sb_invalidate(void) {{}}
static void ui_mark_dirty(int screen) {{ (void)screen; }}
static void ui_flush_dirty(void) {{}}
static void ui_inhibit_flush(bool inhibit) {{ (void)inhibit; }}

void action_wait_for_release_preserve_queue(void);
void action_handoff_enter(void);
void button_clear_pressed(void);
bool rock_ui_raw(void);

{shortcut_src}

{clear_pressed}

{action_parts}

{display_parts}

static void reset_raw_plugin(void)
{{
    button_queue_clear();
    held_buttons = 0;
    app_pop_hook = NULL;
    app_first_frame = false;
    theme_depth = 0;
    theme_floor = 0;
    saved_pixels = saved_buf;
    plugin_pixels = plugin_buf;
    raw = true;
    status_update = false;
    cover_chord = (struct agents_cover_chord_state){{0}};
    shortcut = (struct agents_shortcut_state){{0}};
    button_agents_chord_latched = false;
    agents_nav_request(AGENTS_NAV_NONE, false);
    action_last = (action_last_t){{ .button = BUTTON_REL }};
    rock_action_reset();
}}

/* Pump one native get_action-equivalent button read through wheel_cover + wheel_shortcut. */
static int pump_native_action(int raw_button, bool *cover_fired, int *shortcut_action)
{{
    *cover_fired = false;
    *shortcut_action = ACTION_NONE;
    int btn = wheel_cover_button(raw_button, false, cover_fired);
    if (*cover_fired)
        return ACTION_AGENTS_COVERS;
    return wheel_shortcut_button(btn, false, false, shortcut_action);
}}

/* Drain queued events via native button_get() (raw_ui_filter) and verify none fire Cover Flow. */
static void drain_queue_no_cover(void)
{{
    while (qlen > 0)
    {{
        long btn = button_get(false);
        assert(agents_nav_pending() == AGENTS_NAV_NONE);
        if (btn == BUTTON_REDRAW || btn == BUTTON_NONE)
            continue;
        assert((btn & (BUTTON_SELECT | BUTTON_MENU)) == 0);
    }}
}}

static void post_select_menu_repeat_during_app_pop(void)
{{
    button_queue_post(BUTTON_SELECT | BUTTON_MENU | BUTTON_REPEAT, 0);
}}

static void post_repeat_then_release_both_during_app_pop(void)
{{
    button_queue_post(BUTTON_SELECT | BUTTON_MENU | BUTTON_REPEAT, 0);
    button_queue_post(BUTTON_SELECT | BUTTON_REL, 0);
    button_queue_post(BUTTON_MENU | BUTTON_REL, 0);
    held_buttons = 0;
}}

static void post_repeat_then_release_select_during_app_pop(void)
{{
    button_queue_post(BUTTON_SELECT | BUTTON_MENU | BUTTON_REPEAT, 0);
    button_queue_post(BUTTON_SELECT | BUTTON_REL, 0);
    held_buttons = BUTTON_MENU;
}}

static void post_repeat_then_release_menu_during_app_pop(void)
{{
    button_queue_post(BUTTON_SELECT | BUTTON_MENU | BUTTON_REPEAT, 0);
    button_queue_post(BUTTON_MENU | BUTTON_REL, 0);
    held_buttons = BUTTON_SELECT;
}}

int main(void)
{{
    const int cover = BUTTON_SELECT | BUTTON_MENU;
    const int wps = BUTTON_SELECT | BUTTON_PLAY;

    /* 1. Minesweeper Select+Menu quit held across app-pop, both release orders. */
    for (int order = 0; order < 2; order++)
    {{
        reset_raw_plugin();
        held_buttons = cover;
        app_pop_hook = post_select_menu_repeat_during_app_pop;
        rock_display_stop(true);
        assert(!rock_ui_raw());
        drain_queue_no_cover();

        bool cover_fired = false;
        int shortcut_action = ACTION_NONE;
        /* Further repeats while still held must stay suppressed. */
        int btn = pump_native_action(cover | BUTTON_REPEAT, &cover_fired, &shortcut_action);
        assert(!cover_fired && shortcut_action == ACTION_NONE && btn == BUTTON_NONE);

        /* Release first key, then second key. */
        int first = order ? BUTTON_MENU : BUTTON_SELECT;
        int second = order ? BUTTON_SELECT : BUTTON_MENU;
        held_buttons = second;
        btn = pump_native_action(first | BUTTON_REL, &cover_fired, &shortcut_action);
        assert(!cover_fired && shortcut_action == ACTION_NONE && btn == BUTTON_NONE);

        btn = pump_native_action(second | BUTTON_REPEAT, &cover_fired, &shortcut_action);
        assert(!cover_fired && shortcut_action == ACTION_NONE && btn == BUTTON_NONE);

        held_buttons = 0;
        btn = pump_native_action(second | BUTTON_REL, &cover_fired, &shortcut_action);
        assert(!cover_fired && shortcut_action == ACTION_NONE && btn == BUTTON_NONE);
        assert(!cover_chord.latched);

        /* Fresh Select+Menu after release must still open Cover Flow. */
        held_buttons = cover;
        btn = pump_native_action(cover, &cover_fired, &shortcut_action);
        assert(cover_fired && btn == ACTION_AGENTS_COVERS);
    }}

    /* 2. Repeat queued during app-pop, then both keys released before app-pop ends. */
    reset_raw_plugin();
    held_buttons = cover;
    app_pop_hook = post_repeat_then_release_both_during_app_pop;
    rock_display_stop(true);
    while (qlen > 0)
    {{
        long btn = button_get(false);
        assert(agents_nav_pending() == AGENTS_NAV_NONE);
        assert((btn & BUTTON_REPEAT) == 0);
    }}
    assert(!cover_chord.latched);

    /* 3. Partial release during app-pop: Select released leaving Menu held,
     * and Menu released leaving Select held. Neither may leak repeat or bounce. */
    for (int keep_menu = 0; keep_menu < 2; keep_menu++)
    {{
        reset_raw_plugin();
        held_buttons = cover;
        app_pop_hook = keep_menu ? post_repeat_then_release_select_during_app_pop
                                 : post_repeat_then_release_menu_during_app_pop;
        rock_display_stop(true);
        drain_queue_no_cover();

        int held_key = keep_menu ? BUTTON_MENU : BUTTON_SELECT;
        bool cover_fired = false;
        int shortcut_action = ACTION_NONE;
        /* Held key repeat must be suppressed (no stray ACTION_STD_MENU/OK). */
        int btn = pump_native_action(held_key | BUTTON_REPEAT, &cover_fired, &shortcut_action);
        assert(!cover_fired && btn == BUTTON_NONE);

        /* Accidental bounce of the other chord key must NOT fire Cover Flow. */
        held_buttons = cover;
        btn = pump_native_action(cover, &cover_fired, &shortcut_action);
        assert(!cover_fired && btn == BUTTON_NONE);

        /* Release both -> cleanly unlatched. */
        held_buttons = held_key;
        btn = pump_native_action((cover ^ held_key) | BUTTON_REL, &cover_fired, &shortcut_action);
        assert(!cover_fired && btn == BUTTON_NONE);
        held_buttons = 0;
        btn = pump_native_action(held_key | BUTTON_REL, &cover_fired, &shortcut_action);
        assert(!cover_fired && btn == BUTTON_NONE);
        assert(!cover_chord.latched);
    }}

    /* 4. Native modal (rb->do_menu) entered while Select+Menu or Select+Play is held. */
    reset_raw_plugin();
    held_buttons = cover;
    (void)rock_display_native_begin(false);
    {{
        bool cover_fired = false;
        int shortcut_action = ACTION_NONE;
        int btn = pump_native_action(cover | BUTTON_REPEAT, &cover_fired, &shortcut_action);
        assert(!cover_fired && shortcut_action == ACTION_NONE && btn == BUTTON_NONE);
        held_buttons = BUTTON_MENU;
        assert(pump_native_action(BUTTON_SELECT | BUTTON_REL, &cover_fired, &shortcut_action) == BUTTON_NONE);
        held_buttons = 0;
        assert(pump_native_action(BUTTON_MENU | BUTTON_REL, &cover_fired, &shortcut_action) == BUTTON_NONE);
        assert(!cover_chord.latched);
    }}

    reset_raw_plugin();
    held_buttons = wps;
    (void)rock_display_native_begin(false);
    {{
        bool cover_fired = false;
        int shortcut_action = ACTION_NONE;
        int btn = pump_native_action(wps | BUTTON_REPEAT, &cover_fired, &shortcut_action);
        assert(!cover_fired && shortcut_action == ACTION_NONE && btn == BUTTON_NONE);
        held_buttons = BUTTON_PLAY;
        assert(pump_native_action(BUTTON_SELECT | BUTTON_REL, &cover_fired, &shortcut_action) == BUTTON_NONE);
        held_buttons = 0;
        assert(pump_native_action(BUTTON_PLAY | BUTTON_REL, &cover_fired, &shortcut_action) == BUTTON_NONE);
        assert(!shortcut.latched);
    }}

    /* 5. Video Control Centre: rock_display_native_begin(true) with single Menu held
     * must preserve action_last.wait_for_release and not latch cover_chord. */
    reset_raw_plugin();
    held_buttons = BUTTON_MENU;
    rock_action_last.button = BUTTON_MENU | BUTTON_REPEAT;
    (void)rock_display_native_begin(true);
    assert(action_last.wait_for_release);
    assert(!cover_chord.latched);
    {{
        bool cover_fired = false;
        int shortcut_action = ACTION_NONE;
        held_buttons = 0;
        int btn = pump_native_action(BUTTON_MENU | BUTTON_REL, &cover_fired, &shortcut_action);
        assert(!cover_fired && btn == (BUTTON_MENU | BUTTON_REL));
    }}

    /* 6. rock_display_native_begin(true) with full chord held latches chord cleanly
     * without leaving action_last.wait_for_release stuck. */
    reset_raw_plugin();
    held_buttons = cover;
    rock_action_last.button = cover;
    (void)rock_display_native_begin(true);
    assert(!action_last.wait_for_release);
    assert(cover_chord.latched);

    /* 7. Stale pre-plugin chord latch whose releases were consumed in raw mode
     * is cleared on handoff back to native. */
    reset_raw_plugin();
    cover_chord.latched = true;
    cover_chord.remaining = cover;
    shortcut.latched = true;
    shortcut.remaining = wps;
    held_buttons = 0;
    rock_display_stop(true);
    assert(!cover_chord.latched);
    assert(!shortcut.latched);

    /* 8. Mutual exclusion: latching one chord clears any stale latch on the other
     * so releasing BUTTON_SELECT cannot leave the second chord permanently latched. */
    reset_raw_plugin();
    shortcut.latched = true;
    shortcut.remaining = wps;
    held_buttons = BUTTON_SELECT;
    rock_display_stop(true);
    assert(cover_chord.latched && !shortcut.latched);
    {{
        bool cover_fired = false;
        int shortcut_action = ACTION_NONE;
        held_buttons = 0;
        assert(pump_native_action(BUTTON_SELECT | BUTTON_REL, &cover_fired, &shortcut_action) == BUTTON_NONE);
        assert(!cover_chord.latched && !shortcut.latched);
    }}

    puts("rock chord handoff regression test PASS");
    return 0;
}}
"""


def main() -> None:
    with tempfile.TemporaryDirectory(prefix="rock_chord_handoff_") as tmpdir:
        tmp = Path(tmpdir)
        (tmp / "config.h").write_text("")
        src = tmp / "test.c"
        exe = tmp / "test"
        src.write_text(build_source())
        subprocess.run(
            [
                "cc",
                "-std=gnu11",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-fsanitize=address,undefined",
                "-fno-pie",
                "-no-pie",
                f"-I{tmp}",
                f"-I{ROOT}",
                f"-I{ROOT / 'apps-ipod'}",
                str(src),
                "-o",
                str(exe),
            ],
            check=True,
        )
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
