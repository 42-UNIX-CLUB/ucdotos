// SPDX-License-Identifier: GPL-2.0-or-later
/* Stand-ins for native test builds of libweb: no JavaScript, and fonts that
 * measure every byte as 8 pixels (layout then does not depend on font files). */
#include "web.h"

int script_init(wdoc *d, void (*print)(void *ctx, int level, const char *s, int n), void *ctx, float vw, float vh) { (void)d; (void)print; (void)ctx; (void)vw; (void)vh; return 0; }
int script_run_pending(wdoc *d) { (void)d; return 0; }
int script_dispatch(wdoc *d, wnode *t, const char *type, float x, float y, int b, int k, unsigned cp, int m) { (void)d; (void)t; (void)type; (void)x; (void)y; (void)b; (void)k; (void)cp; (void)m; return 0; }
int script_timers(wdoc *d, double now) { (void)d; (void)now; return -1; }
void script_fire(wdoc *d, const char *type) { (void)d; (void)type; }
void script_free(wdoc *d) { (void)d; }
#ifndef WITH_FONTS
wfont *font_get(int f, int w, int i, float px) { (void)f; (void)w; (void)i; (void)px; return NULL; }
wfont *font_for(wstyle *s) { (void)s; return NULL; }
float font_width(wfont *f, const char *s, int n, float a, float b) { (void)f; (void)s; (void)a; (void)b; return n * 8.0f; }
float font_draw(gfx_surface *g, wfont *f, float x, float y, const char *s, int n, unsigned c, float a, float b) { (void)g; (void)f; (void)y; (void)s; (void)c; (void)a; (void)b; return x + n * 8.0f; }
int font_family_from_list(const char *l) { (void)l; return 0; }
#endif
