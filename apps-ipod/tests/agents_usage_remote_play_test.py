#!/usr/bin/env python3
"""Headless test for dock remote Play/Pause voice input on Agents Usage view.

Compiles production remote decoding (agents_remote.c), remote_context()
(action.c), Agents keymaps (keymap_ipod.c), and Usage voice/key handling
(agents_screen.c) for both Classic/Scrim (REMOTE_AGENTS) and Fruit Company
(REMOTE_AGENTS_FRUIT).
"""
from pathlib import Path
import re
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]


def extract_function(text, name):
    m = re.search(r'(?m)^(?:static )?[\w *]+\b' + name + r'\([^;{}]*\)\s*\{',
                  text)
    assert m, name
    end, depth = m.end(), 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[m.start():end]


def extract_table(text, name):
    m = re.search(
        r'static const struct button_mapping ' + name + r'\[\].*?\n\};',
        text, re.S)
    assert m, name
    return m.group()


def strip_includes(text):
    return re.sub(r'^#include .*$', '', text, flags=re.M)


def main():
    action_src = (ROOT / 'apps-ipod/input/action.c').read_text()
    remote_src = strip_includes(
        (ROOT / 'apps-ipod/input/agents_remote.c').read_text())
    keymap_src = (ROOT / 'apps-ipod/input/keymap_ipod.c').read_text()
    agents_src = (ROOT / 'apps-ipod/screens/system/agents_screen.c').read_text()

    tables = [
        extract_table(keymap_src, 'button_context_agents'),
        extract_table(keymap_src, 'remote_button_context_agents'),
    ]
    remote_ctx_fn = extract_function(action_src, 'remote_context')

    agents_fns = []
    for name in (
        'is_t3',
        'outbox_slot',
        'take_req',
        'talk_target',
        'talk_result',
        'start_talk',
        'finish_talk',
        'talk_is_short',
        'talk_wanted',
        'agents_playback',
        'finish_native_play',
        'voice_view',
    ):
        agents_fns.append(extract_function(agents_src, name))

    talk_start = agents_src.index('            case ACTION_AGENTS_TALK:')
    talk_end = agents_src.index('            case ACTION_NONE:', talk_start)
    talk_arms = agents_src[talk_start:talk_end]

    sel_start = agents_src.index('            case ACTION_AGENTS_SELECT_DOWN:')
    sel_end = agents_src.index('            case ACTION_STD_OK:', sel_start)
    sel_arms = agents_src[sel_start:sel_end]

    actions = sorted(set(re.findall(
        r'\bACTION_[A-Z0-9_]+\b',
        '\n'.join(tables) + talk_arms + sel_arms)))
    action_enum = 'enum { ' + ', '.join(
        f'{a} = {i + 1}' for i, a in enumerate(actions)
        if a not in ('ACTION_NONE', 'ACTION_REMOTE')
    ) + ' };\n#define ACTION_NONE 0\n'

    preamble = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define REMOTE_LOG_DISABLE
#include "firmware/export/remote_log.h"
#define IPOD_ACCESSORY_PROTOCOL
#define HAVE_USB_PODLINK
#include "firmware/target/arm/s5l8702/ipod6g/button-target.h"

#define HZ 100
#define BUTTON_NONE 0
#define BUTTON_REL 0x02000000
#define BUTTON_REPEAT 0x04000000
#define BUTTON_REDRAW 0x20000000
#define BUTTON_MULTIMEDIA 0x10000000
#define BUTTON_MULTIMEDIA_PLAYPAUSE (BUTTON_MULTIMEDIA | 0x01)
#define SYS_EVENT 0x80000000u

#include "apps-ipod/input/agents_remote.h"

#define LAST_ITEM_IN_LIST { 0, 0, 0 }
#define LAST_ITEM_IN_LIST__NEXTLIST(c) { 0, 0, 0 }
struct button_mapping { int action_code, button_code, prereq_button_code; };

enum {
    CONTEXT_STD,
    CONTEXT_LIST,
    CONTEXT_WPS,
    CONTEXT_QUICKSCREEN,
    CONTEXT_AGENTS,
    CONTEXT_PLUGIN = 0x100,
    CONTEXT_PHOTO_VIEW = 0x200,
};
enum {
    ACTIVITY_OTHER,
    ACTIVITY_ALBUMCOVERS,
    ACTIVITY_DATABASEBROWSER,
};
enum { AGENTS_NAV_TRACKS = 1 };
enum { AGENTS_SWITCH_WPS = 2, AGENTS_SWITCH_COVERS = 3, AGENTS_SWITCH_REMOTE_WPS = 4 };
enum view {
    VIEW_SPACES, VIEW_AGENTS, VIEW_DETAIL, VIEW_QUESTION, VIEW_USAGE,
    VIEW_ALERT, VIEW_INPUT, VIEW_ACTIONS, VIEW_CONFIRM
};
enum row_kind { ROW_SPACE, ROW_AGENT, ROW_ALERT };
struct row { unsigned char kind; char id[16]; };
struct gui_synclist { int unused; };

#define ACTION_REMOTE 1
#define TIME_BEFORE(a, b) ((long)((unsigned long)(a) - (unsigned long)(b)) < 0)
#define TIME_AFTER(a, b) ((long)((unsigned long)(b) - (unsigned long)(a)) < 0)
#define OUTBOX 10
#define TALK_REPLY (8 * HZ)
#define PODLINK_CONNECTED 1

static unsigned long current_tick;
static bool fruit_nav;
static enum view view = VIEW_USAGE;
static struct row rows[4];
static int nrows;
static char question_pane[16], detail_pane[16];
static bool talk_remote, talk_discarded, talk_select, talk_toggle, talk_held;
static bool talk_t3, talk_req_up, talk_failed;
static long talk_since, talk_until;
static char talk_req[8], t3_talk_start[8], talk_note[64];
static char outbox[OUTBOX][96];
static int nout;
static unsigned int next_req = 1;
static bool native_play_pending;
static unsigned long native_play_at;
static bool select_down, select_held, select_remote;
static long select_at;
static enum view select_view;
static struct {
    bool hello;
    int voice;
    int nquestions;
    struct { char pane[16]; } questions[1];
} model;

static int playback_toggles, enter_keys, select_longs, switches, covers, last_ret;
static bool done;
static char sent_cmds[64][96];
static int nsent;
static int last_status_flags;

static bool agents_fruit_nav(void) { return fruit_nav; }
static int get_current_activity(void) { return ACTIVITY_OTHER; }
static bool agents_nav_has(int screen) { (void)screen; return false; }
static bool t3_mode(void) { return true; }
static bool mutating_ready(void) { return model.hello; }
static int podlink_state(void) { return PODLINK_CONNECTED; }
static int gui_synclist_get_sel_pos(struct gui_synclist *l) { (void)l; return 0; }
static void agents_shortcut_talking(bool on) { (void)on; }
static bool cider_wps_action(int button) { (void)button; return false; }
static void default_event_handler(int button)
{
    if (button == BUTTON_MULTIMEDIA_PLAYPAUSE)
        playback_toggles++;
}
static int get_action_statuscode(int *raw)
{
    if (raw)
        *raw = 0;
    return last_status_flags;
}
static unsigned long get_action_tick(void) { return current_tick; }
static void activate_select(struct gui_synclist *l)
{
    (void)l;
    if (view == VIEW_USAGE)
        enter_keys++;
}
static void start_talk(struct gui_synclist *list, bool remote);
static void select_long(struct gui_synclist *l)
{
    select_held = true;
    select_longs++;
    if (agents_fruit_nav() && view == VIEW_USAGE)
    {
        start_talk(l, false);
        talk_select = talk_held;
    }
}
static void flush_outbox(void)
{
    for (int i = 0; i < nout; i++)
    {
        assert(nsent < 64);
        strcpy(sent_cmds[nsent++], outbox[i]);
    }
    nout = 0;
}
'''

    harness = r'''
static int lookup_agents(int button)
{
    const struct button_mapping *m = (button & BUTTON_REMOTE) ?
        remote_button_context_agents : button_context_agents;
    for (; m->button_code; m++)
        if (m->button_code == button && m->prereq_button_code == BUTTON_NONE)
            return m->action_code;
    return ACTION_NONE;
}

static struct agents_remote_state rstate;

static void dispatch_button(int button)
{
    if (button == BUTTON_NONE)
        return;
    if (button & BUTTON_MULTIMEDIA)
    {
        default_event_handler(button);
        return;
    }
    int action;
    if (button == REMOTE_SWITCH_BUTTON)
        action = ACTION_AGENTS_REMOTE_SWITCH;
    else if (button == REMOTE_COVERS_BUTTON)
        action = ACTION_AGENTS_REMOTE_COVERS;
    else
        action = lookup_agents(button);
    last_status_flags = (button & BUTTON_REMOTE) ? ACTION_REMOTE : 0;

    struct gui_synclist list = { 0 };
    int ret = 0;
    switch (action)
    {
''' + sel_arms + talk_arms + r'''
        default:
            break;
    }
    if (done)
    {
        last_ret = ret;
        if (ret == AGENTS_SWITCH_REMOTE_WPS || ret == AGENTS_SWITCH_WPS)
            switches++;
        else if (ret == AGENTS_SWITCH_COVERS)
            covers++;
        done = false;
    }
    flush_outbox();
}

static void feed_remote(int button, int held, unsigned long tick)
{
    current_tick = tick;
    int ctx = remote_context(CONTEXT_AGENTS);
    dispatch_button(agents_remote_button(&rstate, ctx, button, held, tick));
    while (rstate.queued)
        dispatch_button(agents_remote_button(&rstate, ctx, BUTTON_NONE, held, tick));
}

static void reset_state(bool fruit)
{
    fruit_nav = fruit;
    view = VIEW_USAGE;
    nrows = 0;
    memset(&rstate, 0, sizeof rstate);
    talk_remote = talk_discarded = talk_select = talk_toggle = talk_held = false;
    talk_t3 = talk_req_up = talk_failed = false;
    talk_req[0] = t3_talk_start[0] = talk_note[0] = '\0';
    native_play_pending = false;
    select_down = select_held = select_remote = false;
    model.hello = true;
    model.voice = 0;
    nout = nsent = playback_toggles = enter_keys = select_longs = 0;
    switches = covers = last_ret = 0;
    done = false;
}

int main(void)
{
    for (int f = 0; f < 2; f++)
    {
        bool fruit = f != 0;

        /* 1. Dock remote Play/Pause hold (>= 300 ms) in VIEW_USAGE starts
         *    voice input (vd ... -) and submits (vu ...) on release. */
        reset_state(fruit);
        feed_remote(BUTTON_RC_PLAY, BUTTON_RC_PLAY, 100);
        assert(nsent == 1 && !strncmp(sent_cmds[0], "vd\t", 3) &&
               strstr(sent_cmds[0], "\t-") != NULL);
        assert(talk_held && talk_remote);
        assert(!talk_wanted()); /* silent during first 300 ms */
        feed_remote(BUTTON_RC_PLAY | BUTTON_REPEAT, BUTTON_RC_PLAY, 130);
        assert(talk_wanted());  /* Talking band visible at 300 ms */
        feed_remote(BUTTON_RC_PLAY | BUTTON_REL, 0, 150);
        assert(nsent == 2 && !strncmp(sent_cmds[1], "vu\t", 3));
        assert(!talk_held);
        assert(playback_toggles == 0);
        assert(enter_keys == 0);

        /* 2. Dock remote Play/Pause single tap (< 300 ms) discards speculative
         *    vd with vc and sends Select (Enter in Usage) after tap window. */
        reset_state(fruit);
        feed_remote(BUTTON_RC_PLAY, BUTTON_RC_PLAY, 200);
        assert(nsent == 1 && !strncmp(sent_cmds[0], "vd\t", 3));
        feed_remote(BUTTON_RC_PLAY | BUTTON_REL, 0, 212);
        assert(nsent == 2 && !strncmp(sent_cmds[1], "vc\t", 3));
        assert(!talk_held && !talk_wanted());
        feed_remote(BUTTON_NONE, 0, 235);
        assert(enter_keys == 1);
        assert(playback_toggles == 0);

        /* 3. Dock remote Play/Pause double-tap switches to remote WPS. */
        reset_state(fruit);
        feed_remote(BUTTON_RC_PLAY, BUTTON_RC_PLAY, 300);
        feed_remote(BUTTON_RC_PLAY | BUTTON_REL, 0, 310);
        feed_remote(BUTTON_RC_PLAY, BUTTON_RC_PLAY, 318);
        feed_remote(BUTTON_RC_PLAY | BUTTON_REL, 0, 328);
        feed_remote(BUTTON_NONE, 0, 355);
        assert(switches == 1 && last_ret == AGENTS_SWITCH_REMOTE_WPS);
        assert(nsent == 4 && !strncmp(sent_cmds[1], "vc\t", 3) &&
               !strncmp(sent_cmds[3], "vc\t", 3));

        /* 4. Dock remote Play/Pause triple-tap toggles Cover Flow. */
        reset_state(fruit);
        for (int tap = 0; tap < 3; tap++)
        {
            unsigned long t = 400 + (unsigned long)tap * 18;
            feed_remote(BUTTON_RC_PLAY, BUTTON_RC_PLAY, t);
            feed_remote(BUTTON_RC_PLAY | BUTTON_REL, 0, t + 10);
        }
        assert(covers == 1 && last_ret == AGENTS_SWITCH_COVERS);
    }

    /* 5. In Fruit Company, explicit EP0 Select hold still drives SELECT voice. */
    reset_state(true);
    feed_remote(BUTTON_RC_SELECT, BUTTON_RC_SELECT, 500);
    feed_remote(BUTTON_RC_SELECT | BUTTON_REPEAT, BUTTON_RC_SELECT, 530);
    assert(select_longs == 1 && talk_held && talk_select);
    assert(nsent == 1 && !strncmp(sent_cmds[0], "vd\t", 3));
    feed_remote(BUTTON_RC_SELECT | BUTTON_REL, 0, 560);
    assert(nsent == 2 && !strncmp(sent_cmds[1], "vu\t", 3));
    assert(!talk_held);

    puts("Agents Usage dock remote Play/Pause (Classic/Scrim + Fruit Company) PASS");
    return 0;
}
'''

    with tempfile.TemporaryDirectory() as tmp:
        out = Path(tmp)
        (out / 'config.h').write_text('')
        src = (
            preamble
            + action_enum
            + '\n'.join(tables)
            + '\n'
            + remote_src
            + '\n'
            + remote_ctx_fn
            + '\n'
            + '\n'.join(agents_fns)
            + '\n'
            + harness
        )
        c_file = out / 'test.c'
        bin_file = out / 'test'
        c_file.write_text(src)
        subprocess.run([
            'cc', '-std=gnu11', '-Wall', '-Wextra', '-Werror',
            '-Wno-unused-function', '-g',
            '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
            '-fno-pie', '-no-pie',
            '-I', str(out), '-I', str(ROOT), '-I', str(ROOT / 'apps-ipod'),
            str(c_file), '-o', str(bin_file),
        ], check=True)
        subprocess.run([str(bin_file)], check=True)


if __name__ == '__main__':
    main()
