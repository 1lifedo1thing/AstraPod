/* PodBox native theme loading and Settings UI. GPL version 2+. */
#include "config.h"
#include "core_alloc.h"
#include "dir.h"
#include "file.h"
#include "font.h"
#include "lang.h"
#include "logfile.h"
#include "powermgmt.h"
#include "rbpaths.h"
#include "root_menu.h"
#include "draw/viewport.h"
#include "lcd.h"
#include "metadata/album_palette.h"
#include "settings/settings.h"
#ifdef HAVE_USB_PODLINK
#include "screens/system/agents_background.h"
#endif
#include "widgets/list.h"
#include "widgets/yesno.h"
#include "menu_pane.h"
#include "native_theme_runtime.h"
#include <limits.h>
#include <stdio.h>
#include <string.h>

#define NATIVE_THEME_DIR ROCKBOX_DIR "/native-themes"
#define NATIVE_THEME_EXT ".podtheme"

static int current_theme;
static char current_name[UI_THEME_NAME_MAX] = "scrim";
static int override_theme;
static char override_name[UI_THEME_NAME_MAX];
static int override_depth;
static unsigned generation;

static int active_theme_handle(void)
{
    return override_theme > 0 ? override_theme : current_theme;
}

static void apply_active_palette(void)
{
    int handle = active_theme_handle();
    if (handle > 0)
    {
        struct ui_theme *tokens = core_get_data_pinned(handle);
        lcd_set_glyph_palette(tokens->color, UI_COLOR_COUNT);
        core_put_data_pinned(tokens);
    }
    else
    {
        struct ui_theme scrim;
        ui_theme_builtin(&scrim, UI_THEME_SCRIM);
        lcd_set_glyph_palette(scrim.color, UI_COLOR_COUNT);
    }
}

static bool valid_name(const char *name, size_t len)
{
    if (!len || len >= UI_THEME_NAME_MAX)
        return false;
    for (size_t i = 0; i < len; ++i)
    {
        char c = name[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '-' || c == '_'))
            return false;
    }
    return true;
}

/* The built-in theme called `name`, or -1. Retired names are reserved so
 * a theme file cannot take over an upgraded player's saved selection. */
static int builtin_id(const char *name, size_t len)
{
    if (len == 5 && !strncasecmp(name, "light", len))
        return UI_THEME_SCRIM;
    if (len == 7 && !memcmp(name, "plastic", 7))
        return UI_THEME_CLASSIC;
    for (int id = 0; id < UI_THEME_BUILTIN_COUNT; ++id)
    {
        const char *builtin = ui_theme_builtin_name(id);
        if (strlen(builtin) == len && !memcmp(builtin, name, len))
            return id;
    }
    return -1;
}

static bool theme_from_file(struct ui_theme *theme, const char *name)
{
    char path[sizeof(NATIVE_THEME_DIR NATIVE_THEME_EXT) + UI_THEME_NAME_MAX];
    snprintf(path, sizeof(path), NATIVE_THEME_DIR "/%s" NATIVE_THEME_EXT, name);
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return false;
    off_t size = ffilesize(fd);
    bool ok = false;
    if (size > 0 && size <= UI_THEME_FILE_MAX)
    {
        int handle = core_alloc_free_space(size);
        if (handle > 0)
        {
            char *data = core_get_data_pinned(handle);
            ok = read(fd, data, size) == size && ui_theme_parse(theme, data, size);
            core_put_data_pinned(data);
            core_free(handle);
        }
    }
    close(fd);
    return ok;
}

static void theme_font_path(char *path, size_t size, const char *name, int role)
{
    if (role != UI_FONT_ICON && !strcmp(name, "11-noto-sans"))
        name = "10-noto-sans";
    snprintf(path, size, FONT_DIR "/%s.%s", name, role == UI_FONT_ICON ? "fnt" : "pbf");
}

static bool theme_has_fonts(const struct ui_theme *theme)
{
    char path[sizeof(FONT_DIR "/.pbf") + UI_THEME_FONT_NAME_MAX];
    for (int i = 0; i < UI_FONT_COUNT; ++i)
    {
        theme_font_path(path, sizeof(path), theme->font[i], i);
        int fd = open(path, O_RDONLY);
        if (fd < 0)
            return false;
        char magic[4];
        bool valid = ffilesize(fd) >= 36 &&
                     read(fd, magic, sizeof(magic)) == sizeof(magic) &&
                     !memcmp(magic, i == UI_FONT_ICON ? "RB12" : "PBF1", sizeof(magic));
        close(fd);
        if (!valid)
            return false;
    }
    return true;
}

static bool select_theme(const char *name, bool fallback)
{
    bool name_ok = valid_name(name, strlen(name));
    bool valid = false;
    int replacement = name_ok ? core_alloc_free_space(sizeof(struct ui_theme)) : 0;
    if (replacement > 0)
    {
        struct ui_theme *tokens = core_get_data_pinned(replacement);
        int builtin = builtin_id(name, strlen(name));
        if (builtin >= 0)
        {
            ui_theme_builtin(tokens, builtin);
            valid = true;
        }
        else
            valid = theme_from_file(tokens, name) && theme_has_fonts(tokens);
        if (valid && override_theme <= 0)
            lcd_set_glyph_palette(tokens->color, UI_COLOR_COUNT);
        core_put_data_pinned(tokens);
        if (!valid)
            replacement = core_free(replacement);
    }
    if (!valid && !fallback)
        return false;

    if (current_theme > 0)
        core_free(current_theme);
    current_theme = replacement > 0 ? replacement : 0;
    snprintf(current_name, sizeof current_name, "%s", valid ? name : "scrim");
    if (override_theme <= 0)
        ++generation;

    if (!valid)
    {
        int fd = logfile_open(ROCKBOX_DIR "/native-theme.log");
        if (fd >= 0)
        {
            logfile_printf(fd, "Native theme rejected, using Scrim (%s)\n",
                           name_ok ? name : "invalid name");
            logfile_close(fd);
        }
    }
    return valid;
}

static const char *canonical_theme_name(const char *name)
{
    int id = builtin_id(name, strlen(name));
    return id < 0 ? name : ui_theme_builtin_name(id);
}

void ui_theme_apply_settings(void)
{
    const char *saved = global_settings.native_theme;
    const char *name = canonical_theme_name(saved);
    if (strcmp(saved, name))
    {
        strcpy(global_settings.native_theme, name);
        settings_save();
    }
    select_theme(global_settings.native_theme, true);
}

bool ui_theme_set(const char *name, bool fallback)
{
    name = canonical_theme_name(name);
    bool applied = select_theme(name, fallback);

    if (applied || fallback)
    {
        snprintf(global_settings.native_theme,
                 sizeof(global_settings.native_theme), "%s",
                 applied ? name : "scrim");
        settings_apply_display_colors();
        viewportmanager_theme_changed(THEME_STATUSBAR | THEME_UI_VIEWPORT);
        settings_save();
    }
    return applied;
}

bool ui_theme_override_push(enum ui_theme_builtin_id id)
{
    const char *name = ui_theme_builtin_name(id);
    if (!name)
        return false;
    if (override_depth > 0)
    {
        ++override_depth;
        return true;
    }
    int handle = core_alloc_free_space(sizeof(struct ui_theme));
    if (handle <= 0)
        return false;
    struct ui_theme *tokens = core_get_data_pinned(handle);
    ui_theme_builtin(tokens, id);
    lcd_set_glyph_palette(tokens->color, UI_COLOR_COUNT);
    core_put_data_pinned(tokens);
    override_theme = handle;
    snprintf(override_name, sizeof override_name, "%s", name);
    override_depth = 1;
    ++generation;
    settings_apply_display_colors();
    viewportmanager_theme_changed(THEME_STATUSBAR | THEME_UI_VIEWPORT);
    return true;
}

void ui_theme_override_pop(void)
{
    if (override_depth <= 0)
        return;
    if (--override_depth > 0)
        return;
    if (override_theme > 0)
        override_theme = core_free(override_theme);
    override_name[0] = '\0';
    apply_active_palette();
    ++generation;
    if (!menu_pane_themed())
        menu_pane_page(false);
    settings_apply_display_colors();
    viewportmanager_theme_changed(THEME_STATUSBAR | THEME_UI_VIEWPORT);
}

const char *ui_theme_active_name(void)
{
    return override_theme > 0 ? override_name : current_name;
}

void ui_theme_snapshot(struct ui_theme *out)
{
    int handle = active_theme_handle();
    if (handle > 0)
    {
        struct ui_theme *theme = core_get_data_pinned(handle);
        *out = *theme;
        core_put_data_pinned(theme);
    }
    else
        ui_theme_builtin(out, UI_THEME_SCRIM);
}

unsigned ui_theme_generation(void)
{
    return generation;
}

unsigned ui_theme_metric(enum ui_metric_role role)
{
    int handle = active_theme_handle();
    if (handle <= 0)
        return ui_theme_builtin_metric(role);
    struct ui_theme *theme = core_get_data_pinned(handle);
    unsigned value = theme->metric[role];
    core_put_data_pinned(theme);
    return value;
}

unsigned ui_theme_rgb565(enum ui_color_role role)
{
    struct ui_album_palette palette;
    album_palette_snapshot(&palette);

    uint32_t rgb;
    int handle = active_theme_handle();
    if (handle > 0)
    {
        struct ui_theme *theme = core_get_data_pinned(handle);
        rgb = ui_theme_color(theme, role, &palette);
        core_put_data_pinned(theme);
    }
    else
        rgb = ui_theme_color(NULL, role, &palette);
    return LCD_RGBPACK(rgb >> 16, (rgb >> 8) & 255, rgb & 255);
}

unsigned ui_theme_duration(unsigned frames)
{
    if (!global_settings.animations)
        return 0;
    int handle = active_theme_handle();
    if (handle <= 0)
        return frames;

    struct ui_theme *theme = core_get_data_pinned(handle);
    unsigned scale = theme->motion_scale;
    core_put_data_pinned(theme);
    return ((uint64_t)frames * scale + UI_THEME_MOTION_ONE / 2) / UI_THEME_MOTION_ONE;
}

unsigned ui_theme_motion(enum ui_motion_role role, unsigned frames,
                         unsigned base)
{
    unsigned motion = UI_MOTION_DEFAULT;
    int handle = active_theme_handle();
    if (handle > 0)
    {
        struct ui_theme *theme = core_get_data_pinned(handle);
        motion = theme->motion[role];
        core_put_data_pinned(theme);
    }
    if (motion != UI_MOTION_DEFAULT && base)
        frames = (frames * motion + base / 2) / base;
    return ui_theme_duration(frames);
}

unsigned ui_theme_style(enum ui_style_role role)
{
    unsigned style = 0;
    int handle = active_theme_handle();
    if (handle > 0)
    {
        struct ui_theme *theme = core_get_data_pinned(handle);
        style = theme->style[role];
        core_put_data_pinned(theme);
    }
    return style;
}

bool ui_theme_ultra(void)
{
#ifdef HAVE_USB_PODLINK
    if (agents_background_foreground())
        return false;
#endif
    return ui_theme_style(UI_STYLE_MOTION) == UI_MOTION_ULTRA &&
           ui_theme_duration(UI_THEME_MOTION_ONE) > 0;
}

unsigned ui_theme_easing(void)
{
    unsigned easing = UI_EASE_CUBIC;
    int handle = active_theme_handle();
    if (handle > 0)
    {
        struct ui_theme *theme = core_get_data_pinned(handle);
        easing = theme->easing;
        core_put_data_pinned(theme);
    }
    return easing;
}

static int load_theme_font(const char *path, enum ui_font_role role, int glyphs)
{
    /* The bundled RB12 icon face has 460 slots. Keep its complete bitmap
     * table resident so menu and chrome glyphs need no storage reads after
     * a theme switch or a font-cache miss. Other faces keep their own budget. */
    if (role == UI_FONT_ICON &&
        !strcmp(path, FONT_DIR "/24x24-icons.fnt") && glyphs < 460)
        glyphs = 460;
    return font_load_ex(path, 0, glyphs);
}

int ui_theme_font_load(const struct ui_theme *theme, enum ui_font_role role, int glyphs)
{
    char path[sizeof(FONT_DIR "/.pbf") + UI_THEME_FONT_NAME_MAX];
    theme_font_path(path, sizeof(path), theme->font[role], role);
    return load_theme_font(path, role, glyphs);
}

void ui_theme_current_font_path(enum ui_font_role role, char *path, size_t size)
{
    int handle = active_theme_handle();
    if (handle > 0)
    {
        struct ui_theme *theme = core_get_data_pinned(handle);
        theme_font_path(path, size, theme->font[role], role);
        core_put_data_pinned(theme);
    }
    else
        theme_font_path(path, size, ui_theme_builtin_font(role), role);
}

int ui_theme_current_font_load(enum ui_font_role role, int glyphs)
{
    char path[UI_THEME_FONT_PATH_MAX];
    ui_theme_current_font_path(role, path, sizeof(path));
    return load_theme_font(path, role, glyphs);
}

static size_t file_theme_name(const char *file)
{
    size_t len = strlen(file), suffix = sizeof(NATIVE_THEME_EXT) - 1;
    if (len <= suffix || strcmp(file + len - suffix, NATIVE_THEME_EXT))
        return 0;
    len -= suffix;
    return valid_name(file, len) ? len : 0;
}

static int find_themes(char (*names)[UI_THEME_NAME_MAX], int capacity)
{
    DIR *dir = opendir(NATIVE_THEME_DIR);
    if (!dir)
        return 0;
    struct dirent *entry;
    int count = 0;
    while (count < capacity && (entry = readdir(dir)) != NULL)
    {
        size_t len = file_theme_name(entry->d_name);
        if (!len || (dir_get_info(dir, entry).attribute & ATTR_DIRECTORY) ||
            builtin_id(entry->d_name, len) >= 0)
            continue;
        if (names)
        {
            memcpy(names[count], entry->d_name, len);
            names[count][len] = '\0';
        }
        ++count;
    }
    closedir(dir);
    return count;
}

static const char *theme_name(int item, void *data, char *buf, size_t len)
{
    (void)buf;
    (void)len;
    char (*files)[UI_THEME_NAME_MAX] = data;
    static const char *const builtins[UI_THEME_BUILTIN_COUNT] = {
        [UI_THEME_SCRIM] = "Scrim",
        [UI_THEME_CLASSIC] = "Classic",
        [UI_THEME_FRUIT_COMPANY] = "Fruit Company",
        [UI_THEME_FRUIT_COMPANY_ULTRA] = "Fruit Company Ultra",
    };
    return item < UI_THEME_BUILTIN_COUNT ? builtins[item] :
           files[item - UI_THEME_BUILTIN_COUNT];
}

int ui_theme_choose(void)
{
    int count = find_themes(NULL, INT_MAX / UI_THEME_NAME_MAX - UI_THEME_BUILTIN_COUNT);
    int names_handle = count ? core_alloc_free_space(count * UI_THEME_NAME_MAX) : 0;
    char (*files)[UI_THEME_NAME_MAX] = names_handle > 0 ? core_get_data_pinned(names_handle) : NULL;
    count = files ? find_themes(files, count) : 0;

    struct simplelist_info info;
    simplelist_info_init(&info, str(LANG_NATIVE_THEME),
                         count + UI_THEME_BUILTIN_COUNT, files);
    info.fruit_nav = true;
    info.get_name = theme_name;
    if (current_theme > 0)
    {
        const char *selected = global_settings.native_theme;
        int builtin = builtin_id(selected, strlen(selected));
        if (builtin >= 0)
            info.selection = builtin;
        else
            for (int i = 0; i < count; ++i)
                if (!strcmp(files[i], selected))
                {
                    info.selection = i + UI_THEME_BUILTIN_COUNT;
                    break;
                }
    }
    bool to_root = simplelist_show_list(&info);
    if (!to_root && info.selection >= 0)
    {
        const char *name = info.selection < UI_THEME_BUILTIN_COUNT ?
                           ui_theme_builtin_name(info.selection) :
                           files[info.selection - UI_THEME_BUILTIN_COUNT];
        char previous[sizeof(global_settings.native_theme)];
        strcpy(previous, global_settings.native_theme);
        unsigned tree = ui_theme_style(UI_STYLE_MENU_TREE);
        ui_theme_set(name, true);
        /* The menu this list was opened from is no longer the theme's */
        to_root = ui_theme_style(UI_STYLE_MENU_TREE) != tree;
        /* Asked with the new theme showing, which is what Yes keeps */
        if (to_root && tree == UI_MENU_TREE_ASTRAPOD)
        {
            const char *lines[] = { ID2P(LANG_FRUIT_THEME_WARNING),
                                    ID2P(LANG_FRUIT_THEME_WARNING_DETAIL) };
            const struct text_message message = { lines, 2 };
            if (gui_syncyesno_run(&message, NULL, NULL) != YESNO_YES)
            {
                ui_theme_set(previous, true);
                to_root = false;
            }
        }
        /* Persist the chosen theme right away: switching to a theme whose
         * fonts are already in RAM does not wake storage, so the deferred
         * idle save may never fire before a sleep or reset. */
        if (strcmp(global_settings.native_theme, previous) != 0 &&
            battery_level_safe())
            settings_flush();
    }
    if (files)
    {
        core_put_data_pinned(files);
        core_free(names_handle);
    }
    return to_root ? GO_TO_ROOT : 0;
}
