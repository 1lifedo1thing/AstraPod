/* PodBox scene transitions. GPL version 2+. */
#ifndef PODBOX_UI_SCENE_H
#define PODBOX_UI_SCENE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "animation.h"
#include "motion_schedule.h"
#include "lcd.h"

/* A transform draws two retained pages at one position on a reversible path.
 * chrome is the live framebuffer. progress runs from 0 to 256. */
typedef void (*ui_scene_transform)(fb_data *out, const fb_data *back,
                                   const fb_data *front, const fb_data *chrome,
                                   int progress);

struct ui_scene {
    const void *back_page, *front_page;
    struct ui_tween tween;
    int handle, backdrop_handle, composed_offset, last_offset, pan_top;
    int status_height, push_top, row_y, row_pitch, row_count;
    struct ui_motion trace;
    unsigned dim_color, push_half_frames;
    uint32_t requested_at;
    bool target_front, capturing, automatic, vertical, root_entry;
    bool staggered, rows_changed, reuse_target, slide;
    /* A split menu on each surface, a root page without menu chrome, and
     * an outgoing page that stays still under the incoming one. */
    bool back_split, front_split, full_screen, back_still;
    /* Both pages are painted on the list backdrop, which stays still under
     * them. */
    bool still_backdrop;
    /* The motion runs against the direction it was captured in, and keeps
     * the geometry that capture gave it. */
    bool reversed;
    ui_scene_transform transform;
    void (*refresh_chrome)(void);
    unsigned transform_frames;
};

/* The UI thread owns a scene from capture through the end of its transition.
 * The page painter continues to own the canonical framebuffer. */
bool ui_scene_capture(struct ui_scene *scene, const void *from, const void *to,
                      bool push);
/* Move adjacent pages together below the fixed chrome. */
bool ui_scene_capture_pan(struct ui_scene *scene, const void *from, const void *to,
                          int direction, int top);
/* Slide a complete page as one surface for a screen-specific duration. For
 * adjacent pages, direction is ±1 and status_height holds the chrome fixed. */
bool ui_scene_capture_timed_page(struct ui_scene *scene, const void *from,
                                 const void *to, bool push, int direction,
                                 int status_height, unsigned frames);
/* The incoming list reports the already-painted visible row bands. */
void ui_scene_push_rows(int y, int pitch, int count);
void ui_scene_snap_push(void);
bool ui_scene_preparing(void);
void ui_scene_start(struct ui_scene *scene);
void ui_scene_update(struct ui_scene *scene, bool target_changed);
int ui_scene_timeout(const struct ui_scene *scene, int timeout);
void ui_scene_cancel(struct ui_scene *scene);
void ui_scene_discard(struct ui_scene *scene);
void ui_scene_interrupt(void);
void ui_scene_fade_out(void);
/* Root-level screens hand their first painted frame to the action pump.
 * full_screen marks a page that does not keep the menu chrome. */
void ui_scene_enter(struct ui_scene *, const void *from, const void *to, bool push,
                    bool full_screen);
void ui_scene_boot(struct ui_scene *scene);
/* A full-page picker retains its underlying page until dismissal. */
void ui_scene_open_modal(struct ui_scene *scene, const char *route);
bool ui_scene_capture_modal(struct ui_scene *scene);
void ui_scene_open_transform(struct ui_scene *scene, const char *route,
                             unsigned frames, ui_scene_transform transform,
                             void (*refresh_chrome)(void));
/* Why the last capture failed: "motion-off", "lcd-off", "busy" or
 * "no-memory"; "-" after one that worked. */
const char *ui_scene_capture_failure(void);
void ui_scene_show_modal(struct ui_scene *scene, const char *route);
/* Present a crossfade without modifying the page framebuffer. Optional
 * screen-space column spans keep moving artwork opaque (end exclusive). */
bool ui_scene_present_fade(struct ui_scene *scene, unsigned opacity,
                           const int16_t *art_top, const int16_t *art_end);
/* Present the retained split menu over the page: its rows at list_x and its
 * pane pane_x right of the pane's own place. Neither changes the page. */
bool ui_scene_present_split(struct ui_scene *scene, int list_x, int pane_x);
/* Fruit Cover Flow keeps the full slideshow texture behind the departing
 * rows. 'clear' is true once both layers are offscreen. */
bool ui_scene_present_cover_split(struct ui_scene *scene, int away,
                                  bool wall_dirty, bool *clear);
bool ui_scene_restore_modal(struct ui_scene *scene);
/* Draw the retained parent page afresh, off screen. The painter is given the
 * parent's page key and returns false, having drawn nothing, for a page it
 * does not know. */
void ui_scene_set_parent_painter(bool (*paint)(const void *page));
/* The cover backdrop lists paint under their rows: the buflib handle of a
 * screen-sized image, or 0 when there is none. A push or pop between two
 * pages painted on it moves only what is drawn over it. */
void ui_scene_set_backdrop_source(int (*source)(void));
bool ui_scene_repaint_backdrop(struct ui_scene *scene);
bool ui_scene_capture_page(struct ui_scene *scene);
void ui_scene_finish_page(struct ui_scene *scene);
void ui_scene_open_page(struct ui_scene *scene, const char *route);
const void *ui_scene_modal_parent(void);
void ui_scene_modal_restored(const void *page);
int ui_scene_modal_body_offset(int offset, int status_height);
/* Returns true after restoring the retained backdrop to the framebuffer. */
bool ui_scene_close_modal(struct ui_scene *scene, bool animate, const char *route);
bool ui_scene_automatic(void);
/* Present a full-height page offset down over another full-height page. */
void ui_scene_compose_sheet(fb_data *out, const fb_data *back,
                            const fb_data *front, int offset);
int ui_scene_poll(int timeout);
/* Space to leave free when laying out a new playback buffer. */
size_t ui_scene_reserve_size(void);
void ui_scene_warm_workspace(void);

#endif
