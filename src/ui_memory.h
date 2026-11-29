/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef UI_MEMORY_H
#define UI_MEMORY_H

#include <SDL.h>
#include <glib.h>

/* Memory pressure, hidden-window trimming and reports (ui_memory.c). */
void ui_memory_start(void);
void ui_memory_stop(void);
void ui_memory_visibility(gboolean visible);
void ui_memory_renderer_ready(void);
gboolean ui_memory_event(const SDL_Event *e);
void ui_memory_idle(void);

#endif
