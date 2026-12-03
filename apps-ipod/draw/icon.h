/***************************************************************************
 * Original code from RockBox
 * was: apps/gui/icon.h
 * Copyright (C) 2005 by Kevin Ferrare
 * GNU General Public License (version 2+)
 *
 * Interface to icon.c and the themable_icons enum -- the canonical list of
 * icon slots the UI and skins refer to.
 ****************************************************************************/

#ifndef _GUI_ICON_H_
#define _GUI_ICON_H_
#include "screen_access.h"
/* Defines a type for the icons since it's not the same thing on
 * char-based displays and bitmap displays */
typedef const unsigned char * ICON;

/* Don't #ifdef icon values, or we wont be able to use the same 
   bmp for every target. */
enum themable_icons {
    NOICON = -1,
    Icon_NOICON = NOICON, /* Dont put this in a .bmp */
    Icon_Audio,
    Icon_Folder,
    Icon_Playlist,
    Icon_Cursor,
    Icon_Wps,
    Icon_Firmware,
    Icon_Font,
    Icon_Language,
    Icon_Config,
    Icon_Plugin,
    Icon_Bookmark,
    Icon_Preset,
    Icon_Queued,
    Icon_Moving,
    Icon_Keyboard,
    Icon_Reverse_Cursor,
    Icon_Questionmark,
    Icon_Menu_setting,
    Icon_Menu_functioncall,
    Icon_Submenu,
    Icon_Submenu_Entered,
    Icon_Recording,
    Icon_Voice,
    Icon_General_settings_menu,
    Icon_System_menu,
    Icon_Playback_menu,
    Icon_Display_menu,
    Icon_Remote_Display_menu,
    Icon_Radio_screen,
    Icon_file_view_menu,
    Icon_EQ,
    Icon_Rockbox,
    Icon_Last_Themeable,

    /* Native file-list glyphs outside the built-in bitmap strip. */
    Icon_Document = Icon_Last_Themeable + 1,
    Icon_Image,
    Icon_Book,
    Icon_Lyrics,
    Icon_Video,

    /* Keep the enum wide enough for ICON_GLYPH() under ARM -fshort-enums. */
    Icon_Glyph_Base = 0x10000,
    Icon_Glyph_Max  = 0x1ffff,
};

/* A row that names its own glyph in the theme's icon font: ICON_GLYPH(cp)
 * draws codepoint cp. */
#define ICON_GLYPH_BASE Icon_Glyph_Base
#define ICON_GLYPH(cp) ((enum themable_icons)(ICON_GLYPH_BASE + (cp)))
#define ICON_IS_GLYPH(icon) ((int)(icon) >= ICON_GLYPH_BASE)
#define ICON_GLYPH_CODE(icon) ((int)(icon) - ICON_GLYPH_BASE)

_Static_assert(sizeof(enum themable_icons) >= 4,
               "enum themable_icons must hold ICON_GLYPH() codepoints");

/*
 * Draws a cursor at a given position, if th
 * - screen : the screen where we put the cursor
 * - x, y : the position, in character, not in pixel !!
 * - on : true if the cursor must be shown, false if it must be erased
 */
extern void screen_put_cursorxy(struct screen * screen, int x, int y, bool on);

/*
 * Put an icon on a screen at a given position
 * (the position is given in characters)
 * If the given icon is Icon_blank, the icon
 * at the given position will be erased
 * - screen : the screen where we put our icon
 * - x, y : the position, pixel value !!
 * - icon : the icon to put
 */
extern void screen_put_iconxy(struct screen * screen,
                              int x, int y, enum themable_icons icon);
/* For both of these, the icon will be placed in the center of the rectangle */
/* as above, but x,y are letter position, NOT PIXEL */
extern void screen_put_icon(struct screen * screen,
                              int x, int y, enum themable_icons icon);
/* as above (x,y are letter pos), but with a pxiel offset for both */
extern void screen_put_icon_with_offset(struct screen * display, 
                       int x, int y, int off_x, int off_y,
                       enum themable_icons icon);


int get_icon_width(enum screen_type screen_type);
int get_icon_height(enum screen_type screen_type);
int get_icon_format(enum screen_type screen_type);

int get_icon_format(enum screen_type screen_type);


#endif /*_GUI_ICON_H_*/
