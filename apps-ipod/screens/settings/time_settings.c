/***************************************************************************
 * Original code from RockBox
 * was: apps/menus/time_menu.c
 * Copyright (C) 2007 Jonathan Gordon
 * GNU General Public License (version 2+)
 *
 * Time and date menu: sets the clock and the display format.
 ****************************************************************************/

#include <stdbool.h>
#include <stddef.h>
#include <limits.h>
#include "config.h"
#include "string.h"
#include "lang.h"
#include "timefuncs.h"
#include "input/action.h"
#include "settings/settings.h"
#include "widgets/menu.h"
#include "ui/scene.h"
#include "system/activity.h"
#include "system/format_time.h"
#include "widgets/keyboard.h"
#include "speech/talk.h"
#include "time.h"
#include "screens/system/time_set.h"
#include "system.h"


static int timedate_set(void)
{
    /* Make a local copy of the time struct */
    struct tm tm = *get_time();
    int result;

    /* do some range checks */
    /* This prevents problems with time/date setting after a power loss */
    if (!valid_time(&tm))
    {
/* Macros to convert a 2-digit string to a decimal constant. 
        (YEAR), MONTH and DAY are set by the date command, which outputs
        DAY as 00..31 and MONTH as 01..12. The leading zero would lead to
        misinterpretation as an octal constant. */
#define S100(x) 1 ## x
#define C2DIG2DEC(x) (S100(x)-100)

        tm.tm_hour = 0;
        tm.tm_min  = 0;
        tm.tm_sec  = 0;
        tm.tm_mday = C2DIG2DEC(DAY);
        tm.tm_mon  = C2DIG2DEC(MONTH)-1;
        tm.tm_wday = 1;
        tm.tm_year = YEAR-1900;
    }

    result = (int)set_time_screen(str(LANG_SET_TIME), &tm, true);

    if(tm.tm_year != -1) {
        set_time(&tm);
    }
    return result;
}

MENUITEM_FUNCTION(time_set, 0, ID2P(LANG_SET_TIME),
                  timedate_set, NULL, Icon_NOICON);
MENUITEM_SETTING(time_zone, &global_settings.time_zone, NULL);
#ifdef HAVE_USB_PODLINK
MENUITEM_SETTING(follow_zone, &global_settings.follow_computer_zone, NULL);
MENUITEM_SETTING(sync_computer_time, &global_settings.sync_time_from_computer, NULL);
#endif
MENUITEM_SETTING(timeformat, &global_settings.timeformat, NULL);
MENUITEM_SETTING(time_in_title, &global_settings.time_in_title, NULL);

static bool menu_was_pressed;
static int time_menu_callback(int action,
                              const struct menu_item_ex *this_item,
                              struct gui_synclist *this_list)
{
    (void)this_item;
    (void)this_list;
    switch (action)
    {
        case ACTION_STD_CONTEXT:
            talk_timedate();
            return ACTION_NONE;
        /* need to tell do_menu() to return, but then get time_screen()
           to return 0! ACTION_STD_MENU will return GO_TO_PREVIOUS from here
           so check do_menu()'s return val and menu_was_pressed */
        case ACTION_STD_MENU:
            menu_was_pressed = true;
            break;
    }
    return action;
}


MAKE_MENU(time_menu, ID2P(LANG_TIME_MENU), time_menu_callback, Icon_NOICON,
          &time_set, &time_zone,
#ifdef HAVE_USB_PODLINK
          &follow_zone, &sync_computer_time,
#endif
          &timeformat, &time_in_title);

const struct menu_item_ex *time_settings_menu(void)
{
    return &time_menu;
}

int time_screen(void* ignored)
{
    (void)ignored;
    int ret;
    struct ui_scene scene = {0};
    if (!ui_scene_automatic())
        ui_scene_open_page(&scene, "time-menu-push");
    menu_was_pressed = false;

    push_current_activity(ACTIVITY_TIMEDATESCREEN);

    ret = do_menu(&time_menu, NULL, NULL, false);
    ui_scene_close_modal(&scene, ret != MENU_ATTACHED_USB, "time-menu-pop");
    pop_current_activity();
    /* see comments above in the button callback */
    if (!menu_was_pressed && ret == GO_TO_PREVIOUS)
        return 0;
    return ret;
}
