// SPDX-License-Identifier: GPL-2.0-or-later
/* libweb: a web engine for UC.OS, written for WebAssembly.
 *
 * The pipeline, one file per stage:
 *   net.c      bytes from a file or from http:// through routerd
 *   html.c     bytes to a DOM tree (the WHATWG tokenizer and tree builder)
 *   css.c      text to a CSSOM: rules, selectors, declarations
 *   style.c    the cascade: a computed style for every element
 *   layout.c   boxes: block, inline, floats, lists, tables, flex, positioning
 *   paint.c    boxes to pixels on a libgfx surface
 *   font.c     the font faces and text measurement
 *   dom.c      the tree itself, atoms, serialization
 *   script.c   page scripts and the DOM for JavaScript (libjs)
 *
 * Choices made for WebAssembly: names are atoms (small integers) so that
 * matching compares integers; the cascade sorts rules into buckets by their
 * rightmost id, class and tag; layout uses floats (wasm has fast f32); paint
 * touches only the boxes that cross the visible rectangle. */
#ifndef WEB_H
#define WEB_H

#include <stddef.h>
#include "gfx.h"

/* ------------------------------------------------------------------ buffers */
typedef struct { char *p; int len, cap; } wbuf;
void wbuf_put(wbuf *b, const void *s, int n);
void wbuf_putc(wbuf *b, int c);
void wbuf_puts(wbuf *b, const char *s);
void wbuf_utf8(wbuf *b, unsigned cp);           /* append one code point as UTF-8 */
void wbuf_printf(wbuf *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
char *wbuf_take(wbuf *b);                       /* NUL-terminated, the buffer is emptied */
void wbuf_free(wbuf *b);
char *wstrndup(const char *s, int n);
int wstrieq(const char *a, const char *b);      /* ASCII case-insensitive equality */
int wstrnieq(const char *a, const char *b, int n);
unsigned wutf8_next(const char **p, const char *end);

/* -------------------------------------------------------------------- atoms */
/* Every tag, attribute and CSS property name the engine knows has a fixed
 * number; any other name gets one the first time it is seen. */
#define WEB_ATOMS(X) \
  X(none, "") \
  /* tags */ \
  X(html, "html") X(head, "head") X(body, "body") X(title, "title") X(meta, "meta") X(link, "link") \
  X(style, "style") X(script, "script") X(noscript, "noscript") X(template_, "template") X(base, "base") \
  X(basefont, "basefont") X(bgsound, "bgsound") X(div, "div") X(span, "span") X(p, "p") X(a, "a") \
  X(b, "b") X(i, "i") X(u, "u") X(s, "s") X(em, "em") X(strong, "strong") X(small, "small") \
  X(big, "big") X(code, "code") X(pre, "pre") X(kbd, "kbd") X(samp, "samp") X(var, "var") X(tt, "tt") \
  X(sub, "sub") X(sup, "sup") X(mark, "mark") X(abbr, "abbr") X(cite, "cite") X(q, "q") X(dfn, "dfn") \
  X(del, "del") X(ins, "ins") X(strike, "strike") X(font, "font") X(nobr, "nobr") X(time, "time") \
  X(h1, "h1") X(h2, "h2") X(h3, "h3") X(h4, "h4") X(h5, "h5") X(h6, "h6") X(hgroup, "hgroup") \
  X(ul, "ul") X(ol, "ol") X(li, "li") X(dl, "dl") X(dt, "dt") X(dd, "dd") X(menu, "menu") X(dir, "dir") \
  X(table, "table") X(caption, "caption") X(colgroup, "colgroup") X(col, "col") X(thead, "thead") \
  X(tbody, "tbody") X(tfoot, "tfoot") X(tr, "tr") X(td, "td") X(th, "th") \
  X(form, "form") X(input, "input") X(button, "button") X(select, "select") X(option, "option") \
  X(optgroup, "optgroup") X(textarea, "textarea") X(label, "label") X(fieldset, "fieldset") \
  X(legend, "legend") X(datalist, "datalist") X(output, "output") X(progress, "progress") X(meter, "meter") \
  X(keygen, "keygen") X(img, "img") X(image, "image") X(picture, "picture") X(source, "source") X(track, "track") \
  X(video, "video") X(audio, "audio") X(canvas, "canvas") X(svg, "svg") X(math, "math") X(iframe, "iframe") \
  X(object, "object") X(embed, "embed") X(param, "param") X(map, "map") X(area, "area") X(br, "br") \
  X(wbr, "wbr") X(hr, "hr") X(blockquote, "blockquote") X(address, "address") X(article, "article") \
  X(aside, "aside") X(footer, "footer") X(header, "header") X(main, "main") X(nav, "nav") \
  X(section, "section") X(figure, "figure") X(figcaption, "figcaption") X(details, "details") \
  X(summary, "summary") X(dialog, "dialog") X(center, "center") X(listing, "listing") X(xmp, "xmp") \
  X(plaintext, "plaintext") X(marquee, "marquee") X(applet, "applet") X(frameset, "frameset") \
  X(frame, "frame") X(noframes, "noframes") X(noembed, "noembed") X(search, "search") X(slot, "slot") \
  X(ruby, "ruby") X(rb, "rb") X(rp, "rp") X(rt, "rt") X(rtc, "rtc") X(bdi, "bdi") X(bdo, "bdo") \
  X(data, "data") X(foreignObject, "foreignObject") X(desc, "desc") X(mi, "mi") X(mo, "mo") X(mn, "mn") \
  X(ms, "ms") X(mtext, "mtext") X(annotation_xml, "annotation-xml") X(menuitem, "menuitem") \
  /* attributes */ \
  X(id, "id") X(class_, "class") X(href, "href") X(src, "src") X(alt, "alt") X(rel, "rel") X(type, "type") \
  X(name, "name") X(value, "value") X(content, "content") X(charset, "charset") X(http_equiv, "http-equiv") \
  X(width, "width") X(height, "height") X(align, "align") X(valign, "valign") X(color, "color") \
  X(bgcolor, "bgcolor") X(border, "border") X(cellpadding, "cellpadding") X(cellspacing, "cellspacing") \
  X(colspan, "colspan") X(rowspan, "rowspan") X(start, "start") X(reversed, "reversed") X(hidden, "hidden") \
  X(checked, "checked") X(disabled, "disabled") X(selected, "selected") X(placeholder, "placeholder") \
  X(media, "media") X(lang, "lang") X(dir_, "dir") X(onclick, "onclick") X(onload, "onload") \
  X(text, "text") X(face, "face") X(size, "size") X(nowrap, "nowrap") X(prompt, "prompt") X(action, "action") \
  X(target, "target") X(open, "open") X(multiple, "multiple") X(rows, "rows") X(cols, "cols") \
  X(for_, "for") X(readonly, "readonly") X(max, "max") X(min, "min") X(encoding, "encoding") \
  X(defer, "defer") X(async, "async") X(integrity, "integrity") \
  /* CSS properties */ \
  X(display, "display") X(position, "position") X(top, "top") X(right, "right") X(bottom, "bottom") \
  X(left, "left") X(float_, "float") X(clear, "clear") X(min_width, "min-width") X(max_width, "max-width") \
  X(min_height, "min-height") X(max_height, "max-height") X(margin, "margin") X(margin_top, "margin-top") \
  X(margin_right, "margin-right") X(margin_bottom, "margin-bottom") X(margin_left, "margin-left") \
  X(padding, "padding") X(padding_top, "padding-top") X(padding_right, "padding-right") \
  X(padding_bottom, "padding-bottom") X(padding_left, "padding-left") \
  X(border_top, "border-top") X(border_right, "border-right") X(border_bottom, "border-bottom") X(border_left, "border-left") \
  X(border_width, "border-width") X(border_style, "border-style") X(border_color, "border-color") \
  X(border_top_width, "border-top-width") X(border_right_width, "border-right-width") \
  X(border_bottom_width, "border-bottom-width") X(border_left_width, "border-left-width") \
  X(border_top_style, "border-top-style") X(border_right_style, "border-right-style") \
  X(border_bottom_style, "border-bottom-style") X(border_left_style, "border-left-style") \
  X(border_top_color, "border-top-color") X(border_right_color, "border-right-color") \
  X(border_bottom_color, "border-bottom-color") X(border_left_color, "border-left-color") \
  X(border_radius, "border-radius") X(border_top_left_radius, "border-top-left-radius") \
  X(border_top_right_radius, "border-top-right-radius") X(border_bottom_left_radius, "border-bottom-left-radius") \
  X(border_bottom_right_radius, "border-bottom-right-radius") X(box_sizing, "box-sizing") \
  X(background, "background") X(background_color, "background-color") X(background_image, "background-image") \
  X(font_family, "font-family") X(font_size, "font-size") X(font_weight, "font-weight") X(font_style, "font-style") \
  X(font_variant, "font-variant") X(line_height, "line-height") X(text_align, "text-align") \
  X(text_decoration, "text-decoration") X(text_decoration_line, "text-decoration-line") \
  X(text_decoration_color, "text-decoration-color") X(text_transform, "text-transform") \
  X(text_indent, "text-indent") X(letter_spacing, "letter-spacing") X(word_spacing, "word-spacing") \
  X(white_space, "white-space") X(vertical_align, "vertical-align") X(list_style, "list-style") \
  X(list_style_type, "list-style-type") X(list_style_position, "list-style-position") \
  X(visibility, "visibility") X(overflow, "overflow") X(overflow_x, "overflow-x") X(overflow_y, "overflow-y") \
  X(opacity, "opacity") X(z_index, "z-index") X(flex, "flex") X(flex_direction, "flex-direction") \
  X(flex_wrap, "flex-wrap") X(flex_flow, "flex-flow") X(flex_grow, "flex-grow") X(flex_shrink, "flex-shrink") \
  X(flex_basis, "flex-basis") X(justify_content, "justify-content") X(align_items, "align-items") \
  X(align_self, "align-self") X(align_content, "align-content") X(order, "order") X(gap, "gap") \
  X(row_gap, "row-gap") X(column_gap, "column-gap") X(border_collapse, "border-collapse") \
  X(border_spacing, "border-spacing") X(box_shadow, "box-shadow") X(outline, "outline") X(cursor, "cursor") \
  X(table_layout, "table-layout") X(text_overflow, "text-overflow") X(word_break, "word-break") \
  X(overflow_wrap, "overflow-wrap") X(word_wrap, "word-wrap") X(inset, "inset") X(place_items, "place-items") \
  X(justify_items, "justify-items") X(justify_self, "justify-self") X(grid_template_columns, "grid-template-columns") \
  X(aspect_ratio, "aspect-ratio") X(object_fit, "object-fit") X(text_shadow, "text-shadow") X(font_, "font") \
  X(caption_side, "caption-side") X(empty_cells, "empty-cells") X(quotes, "quotes") X(counter_reset, "counter-reset") \
  X(counter_increment, "counter-increment") X(transform, "transform") X(transition, "transition") \
  X(animation, "animation") X(pointer_events, "pointer-events") X(user_select, "user-select") \
  X(outline_offset, "outline-offset") X(accent_color, "accent-color") X(fill, "fill") X(stroke, "stroke")

enum {
#define X(id, s) A_##id,
  WEB_ATOMS(X)
#undef X
  A__COUNT
};
int atom(const char *s, int len);           /* exact (case-sensitive) */
int atom_lower(const char *s, int len);     /* ASCII lowercased first: HTML names */
const char *web_atom_str(int a);

/* ---------------------------------------------------------------------- DOM */
enum { N_DOC = 1, N_ELEM, N_TEXT, N_COMMENT, N_DOCTYPE, N_FRAG };
enum { NS_HTML = 0, NS_SVG, NS_MATHML };
/* element state bits for :hover, :active, :focus, :checked and friends */
/* Elements nested deeper than this get no style, so they make no boxes and
 * are not drawn (Firefox does the same). Layout and paint recurse once per
 * box level, and a WebAssembly stack is small. */
#ifndef WEB_MAX_DEPTH
#define WEB_MAX_DEPTH 512
#endif

/* ST_CONNECTED: the node is in its document's tree. dom.c keeps it, so that
 * isConnected does not walk to the root (a page can nest 100,000 deep). */
/* ST_OPEN: html.c, while parsing: the element is on the stack of open elements. */
/* ST_MARK: script.c, during one walk: "seen". Clear outside it. */
enum { ST_HOVER = 1, ST_ACTIVE = 2, ST_FOCUS = 4, ST_CHECKED = 8, ST_VISITED = 16, ST_CONNECTED = 32, ST_OPEN = 64, ST_MARK = 128 };

typedef struct wattr { int name; char *value; } wattr;
typedef struct wstyle wstyle;
typedef struct wbox wbox;

typedef struct wnode {
  unsigned char type, ns, state, dirty;
  int tag;                                  /* atom, elements only */
  struct wnode *parent, *first, *last, *prev, *next;
  wattr *attrs; int nattrs, cattrs;         /* elements */
  int id_atom;                              /* cached from the id attribute, 0 = none */
  int *classes; int nclasses;               /* cached class atoms */
  char *data; int len;                      /* text and comment data, doctype name */
  wstyle *style;                            /* computed style (elements) */
  wstyle *before, *after;                   /* ::before and ::after, when content is set */
  char *form_value; int caret;              /* the live value of an input or textarea */
  void *js;                                 /* script.c: the wrapper object, if any */
  struct wdoc *doc;
} wnode;

/* The node after x in document order, staying inside root's subtree (root
 * itself is not visited): NULL at the end. Tree walks use it instead of
 * recursion, because a script can nest nodes 100,000 deep. */
/* Bumped by every change to a child list (and every free): caches of
 * sibling positions compare it to know they are still right. */
extern unsigned dom_epoch;
/* Nodes alive in this process (all documents), for memory limits. */
extern size_t dom_live;
/* Many frees at once: between begin and end, web_free only gathers; end
 * frees them all, highest address first (see dom.c). Nests. */
void web_free_begin(void);
void web_free(void *p);
void web_free_end(void);

static inline wnode *dom_next(const wnode *x, const wnode *root) {
  if (x->first) return x->first;
  while (x != root && !x->next) x = x->parent;
  return x == root ? NULL : x->next;
}

struct wsheet;
typedef struct wdoc {
  wnode *root;                              /* the N_DOC node */
  char *url;                                /* where it came from, for relative links */
  char *base;                               /* <base href>, if any */
  struct wsheet **sheets; int nsheets;      /* author style sheets, in document order */
  int quirks;
  unsigned gen;                             /* bumped whenever nodes are freed: cached node pointers must be checked */
  char *title;
  void *script;                             /* script.c state */
  int style_dirty, layout_dirty;
  wnode *focus, *hover, *active;
  struct wimage *images; int nimages;       /* image.c: decoded images by URL */
  struct stable *styles;                    /* style.c: the shared computed styles */
} wdoc;

wnode *dom_new(wdoc *d, int type);
wnode *dom_element(wdoc *d, int tag, int ns);
wnode *dom_text(wdoc *d, const char *s, int n);
void dom_append(wnode *parent, wnode *child);
void dom_insert_before(wnode *parent, wnode *child, wnode *ref);  /* ref NULL = append */
void dom_remove(wnode *child);                                   /* unlinks, does not free */
void dom_free(wnode *n);                                         /* frees the subtree */
const char *dom_attr(const wnode *e, int name);
void dom_set_attr(wnode *e, int name, const char *v, int n);
void dom_remove_attr(wnode *e, int name);
int dom_has_class(const wnode *e, int cls);
void dom_text_content(const wnode *n, wbuf *out);
void dom_serialize(const wnode *n, wbuf *out, int inner);       /* HTML serialization */
void dom_dump(const wnode *n, wbuf *out);                        /* html5lib test tree format */
wnode *dom_find_tag(wnode *n, int tag);                          /* first descendant element */
wnode *dom_by_id(wnode *n, int id_atom);
int dom_is_void(int tag);
void doc_free(wdoc *d);
void doc_mark_dirty(wdoc *d, int what);                          /* 1 style, 2 layout */
char *doc_resolve_url(wdoc *d, const char *rel);                 /* malloc'd absolute URL */
void doc_load_images(wdoc *d);                                   /* fetch and decode every <img src> */
int doc_image(wdoc *d, const wnode *img, unsigned **px, int *w, int *h); /* 1 if decoded */
void doc_free_images(wdoc *d);
int image_decode_png(const unsigned char *p, unsigned long n, unsigned **out, int *w, int *h);
int image_decode_jpeg(const unsigned char *p, unsigned long n, unsigned **out, int *w, int *h);

/* --------------------------------------------------------------------- HTML */
/* Parse a whole document. charset may be NULL (sniffed: BOM, <meta>, UTF-8). */
wdoc *html_parse(const char *bytes, int len, const char *url, const char *charset);
/* Parse a fragment in the context of an element (innerHTML). Children go to parent. */
void html_parse_fragment(wnode *parent, const char *s, int len);
/* Turn bytes in some encoding into UTF-8 (UTF-8, windows-1252, ISO-8859-1, UTF-16). */
char *html_decode(const char *bytes, int len, const char *charset, int *outlen);
int html_entity(const char *name, int len, unsigned cp[2], int *used); /* named references */

/* ---------------------------------------------------------------------- CSS */
enum { CT_IDENT = 1, CT_FUNCTION, CT_AT, CT_HASH, CT_STRING, CT_BAD_STRING, CT_URL, CT_BAD_URL,
       CT_DELIM, CT_NUMBER, CT_PERCENT, CT_DIMENSION, CT_WS, CT_CDO, CT_CDC, CT_COLON, CT_SEMI,
       CT_COMMA, CT_LBRACKET, CT_RBRACKET, CT_LPAREN, CT_RPAREN, CT_LBRACE, CT_RBRACE, CT_EOF };
typedef struct ctoken {
  unsigned char type, is_int, hash_id;      /* hash_id: the hash is a valid identifier */
  unsigned delim;                           /* CT_DELIM: the code point */
  float num;                                /* number, percentage, dimension */
  char *s; int n;                           /* ident, function name, string, url, unit, hash */
} ctoken;

/* a simple selector inside a compound */
enum { SS_TAG = 1, SS_ID, SS_CLASS, SS_ATTR, SS_PSEUDO, SS_PSEUDO_ELEM };
enum { AM_EXISTS = 1, AM_EQ, AM_INCLUDES, AM_DASH, AM_PREFIX, AM_SUFFIX, AM_SUBSTR };
enum { PC_FIRST_CHILD = 1, PC_LAST_CHILD, PC_ONLY_CHILD, PC_NTH_CHILD, PC_NTH_LAST_CHILD,
       PC_NTH_OF_TYPE, PC_NTH_LAST_OF_TYPE, PC_FIRST_OF_TYPE, PC_LAST_OF_TYPE, PC_ONLY_OF_TYPE,
       PC_NOT, PC_IS, PC_WHERE, PC_HAS, PC_ROOT, PC_EMPTY, PC_LINK, PC_VISITED, PC_HOVER, PC_ACTIVE,
       PC_FOCUS, PC_FOCUS_WITHIN, PC_FOCUS_VISIBLE, PC_CHECKED, PC_DISABLED, PC_ENABLED,
       PC_REQUIRED, PC_OPTIONAL, PC_PLACEHOLDER_SHOWN, PC_TARGET, PC_LANG, PC_NEVER };
enum { PE_BEFORE = 1, PE_AFTER, PE_OTHER };
struct csel;
typedef struct csimple {
  unsigned char kind, op, icase, pe;
  int name;                                 /* tag, id, class or attribute atom; pseudo code */
  char *value;                              /* attribute value */
  int a, b;                                 /* :nth-*(an+b) */
  struct csel *args; int nargs;             /* :not() :is() :where() :has() */
} csimple;
enum { COMB_NONE = 0, COMB_DESC, COMB_CHILD, COMB_ADJ, COMB_SIB };
typedef struct ccompound { csimple *s; int n; int comb; /* to the compound on the left */ } ccompound;
typedef struct csel { ccompound *c; int n; unsigned spec; int pe; } csel;  /* c[n-1] is the subject */

typedef struct cdecl_ { int prop; ctoken *v; int nv; unsigned char important; char *name; } cdecl_;
enum { CR_STYLE = 1, CR_MEDIA, CR_IMPORT, CR_FONT_FACE, CR_SUPPORTS, CR_OTHER };
typedef struct crule {
  int type;
  csel *sel; int nsel;                      /* CR_STYLE */
  cdecl_ *decl; int ndecl;
  char *prelude;                            /* @media / @supports condition text, @import url */
  struct crule *kids; int nkids;            /* @media, @supports */
} crule;
typedef struct wsheet { crule *rules; int nrules; char *url; int origin; /* 0 UA, 1 author */ } wsheet;

wsheet *css_parse(const char *s, int len, const char *url);
void css_free(wsheet *sh);
int css_parse_decls(const char *s, int len, cdecl_ **out);   /* a style attribute */
void css_free_decls(cdecl_ *d, int n);
int css_tokenize(const char *s, int len, ctoken **out);      /* the tokens, ending with CT_EOF */
void css_free_tokens(ctoken *t, int n);
int css_parse_selectors(const char *s, int len, csel **out); /* querySelector; -1 = syntax error */
void css_free_selectors(csel *s, int n);
int css_match(const csel *s, const wnode *e);
void css_dump(const wsheet *sh, wbuf *out);                  /* the CSSOM as text */
void css_dump_selector(const csel *s, wbuf *out);

/* -------------------------------------------------------------------- style */
typedef struct { float px, pct; unsigned char kind; } wlen;   /* px + pct% (calc folds to this) */
enum { L_AUTO = 0, L_LEN, L_NONE, L_CONTENT };
static inline wlen wl_px(float v) { wlen l = {v, 0, L_LEN}; return l; }
static inline float wl_resolve(wlen l, float base) { return l.px + l.pct * base / 100.0f; }

enum { D_NONE = 0, D_INLINE, D_BLOCK, D_INLINE_BLOCK, D_LIST_ITEM, D_TABLE, D_INLINE_TABLE,
       D_TABLE_ROW_GROUP, D_TABLE_HEADER_GROUP, D_TABLE_FOOTER_GROUP, D_TABLE_ROW, D_TABLE_CELL,
       D_TABLE_COLUMN, D_TABLE_COLUMN_GROUP, D_TABLE_CAPTION, D_FLEX, D_INLINE_FLEX, D_GRID,
       D_INLINE_GRID, D_CONTENTS, D_FLOW_ROOT };
enum { POS_STATIC = 0, POS_RELATIVE, POS_ABSOLUTE, POS_FIXED, POS_STICKY };
enum { FL_NONE = 0, FL_LEFT, FL_RIGHT };
enum { BS_NONE = 0, BS_HIDDEN, BS_SOLID, BS_DASHED, BS_DOTTED, BS_DOUBLE, BS_GROOVE, BS_RIDGE, BS_INSET, BS_OUTSET };
enum { TA_START = 0, TA_LEFT, TA_RIGHT, TA_CENTER, TA_JUSTIFY, TA_END };
enum { WS_NORMAL = 0, WS_NOWRAP, WS_PRE, WS_PRE_WRAP, WS_PRE_LINE, WS_BREAK_SPACES };
enum { TD_UNDERLINE = 1, TD_OVERLINE = 2, TD_LINE_THROUGH = 4 };
enum { TT_NONE = 0, TT_UPPER, TT_LOWER, TT_CAPITALIZE };
enum { VA_BASELINE = 0, VA_SUB, VA_SUPER, VA_TOP, VA_BOTTOM, VA_MIDDLE, VA_TEXT_TOP, VA_TEXT_BOTTOM, VA_LEN };
enum { LS_NONE = 0, LS_DISC, LS_CIRCLE, LS_SQUARE, LS_DECIMAL, LS_DECIMAL_ZERO, LS_LOWER_ALPHA,
       LS_UPPER_ALPHA, LS_LOWER_ROMAN, LS_UPPER_ROMAN, LS_LOWER_GREEK, LS_DISCLOSURE_OPEN,
       LS_DISCLOSURE_CLOSED, LS_STRING };
enum { OV_VISIBLE = 0, OV_HIDDEN, OV_SCROLL, OV_AUTO, OV_CLIP };
enum { FD_ROW = 0, FD_ROW_REVERSE, FD_COLUMN, FD_COLUMN_REVERSE };
enum { JC_START = 0, JC_END, JC_CENTER, JC_BETWEEN, JC_AROUND, JC_EVENLY, JC_STRETCH, JC_BASELINE, JC_AUTO };
enum { FF_SERIF = 0, FF_SANS, FF_MONO };

typedef struct wshadow { float x, y, blur, spread; unsigned color; unsigned char inset; } wshadow;

struct wstyle {
  unsigned char display, position, float_, clear, box_sizing, visibility, overflow_x, overflow_y;
  unsigned char text_align, white_space, text_transform, vertical_align, list_style_type, list_style_pos;
  unsigned char font_family, font_italic, flex_direction, flex_wrap, justify_content, align_items, align_self,
                align_content, border_collapse, table_layout, text_overflow, word_break, caption_side, pointer_events;
  unsigned char decoration, deco_style;
  unsigned char bstyle[4];                  /* top right bottom left */
  short font_weight;
  wlen width, height, min_width, min_height, max_width, max_height;
  wlen margin[4], padding[4], inset[4];     /* top right bottom left */
  float bwidth[4];
  unsigned bcolor[4];
  float radius[4];                          /* top-left top-right bottom-right bottom-left, px */
  float font_size, line_height;             /* line_height < 0: a multiplier of font_size (-1.2 = 1.2) */
  float letter_spacing, word_spacing, border_spacing;
  wlen text_indent, vertical_len, flex_basis, row_gap, column_gap;
  float flex_grow, flex_shrink, opacity, aspect_ratio;
  int order, z_index, z_auto;
  unsigned color, bg_color, deco_color;
  unsigned bg_grad[4]; int bg_ngrad; float bg_grad_angle;   /* linear-gradient(), up to 4 stops */
  wshadow shadow; int has_shadow;
  int grid_ncols; wlen grid_cols[12];       /* grid-template-columns, simple tracks only */
  /* From here on: pointers and bookkeeping. Everything above is plain data,
   * compared and hashed as bytes when styles are shared (style.c). */
  char *content;                            /* ::before/::after, UTF-8, NULL = none */
  char *list_style_string;
  char *font_family_names;                  /* the family list as written, for script */
  char **custom_name; char **custom_val; int ncustom;    /* custom properties (--x) */
  struct wfont *font_cache; unsigned font_gen;          /* font.c: the face for this style, while font_gen holds */
  /* style.c: computed styles are shared. Elements with equal styles point
   * at one copy in their document's table (a page of 6,000 elements had 13
   * different ones). Nothing may write into a style once it is computed:
   * layout copies one before changing it. */
  unsigned refs, hash;                      /* refs: how many nodes point here */
  struct wstyle *hnext;
};

void style_document(wdoc *d, float vw, float vh);   /* computes every node's style */
/* A node lets go of its style. Nothing is freed here: layouts may still
 * point at it. style_sweep frees the styles no node uses; call it when no
 * layout of the document exists (between layout_free and layout_document).
 * doc_free frees them all. */
void style_release(wstyle *s);
void style_sweep(wdoc *d);
void style_table_free(wdoc *d);
wsheet *style_ua_sheet(void);
int css_parse_color(const ctoken *t, int n, unsigned *out, unsigned current); /* 1 if a colour */
void style_value_string(const wnode *e, int prop, wbuf *out);    /* getComputedStyle */
void style_set_zoom(float z);                                   /* page zoom, 1 = 100% */
float style_zoom(void);
int style_has_dynamic_rules(void);                              /* some rule uses :hover, :focus or :active */
void style_forget(wdoc *d);                                     /* drop the cached rule index of a document */

/* --------------------------------------------------------------------- font */
typedef struct wface wface;
typedef struct wfont { wface *face; float px; float ascent, descent, line_gap; ttf_cache *cache; float scale; } wfont;
wfont *font_get(int family, int weight, int italic, float px);
wfont *font_for(wstyle *s);                  /* font_get for a computed style, cached in the style */
float font_width(wfont *f, const char *s, int n, float letter_spacing, float word_spacing);
float font_draw(gfx_surface *g, wfont *f, float x, float baseline, const char *s, int n, unsigned color,
                float letter_spacing, float word_spacing);
int font_family_from_list(const char *list);   /* FF_SERIF, FF_SANS or FF_MONO */

/* ------------------------------------------------------------------- layout */
enum { BX_BLOCK = 1, BX_INLINE, BX_TEXT, BX_REPLACED, BX_LINE, BX_MARKER, BX_BR };
enum { FR_TEXT = 0, FR_INLINE_BOX, FR_MARKER };
typedef struct wfrag {                       /* a piece of a line */
  unsigned char kind;                        /* FR_TEXT, FR_INLINE_BOX (background and border of an inline element) */
  unsigned char first, last;                 /* FR_INLINE_BOX: the start and the end of the element are on this line */
  float x, y, w, h, baseline;                /* y, h: the line box (text) or the inline box's own height */
  const char *s; int n;
  wfont *font;
  struct wbox *box;                          /* the text box (or inline box) it belongs to */
} wfrag;
struct wbox {
  unsigned char kind, display, anon, positioned, is_float, clips, stacking;
  unsigned char inline_level, fixed, bfc, abs_done;
  unsigned char own_st;                      /* st is this box's own copy (layout changed it), not a shared style */
  float static_x, static_y;                  /* absolutely positioned boxes: where they would have been */
  wnode *node;                               /* NULL for anonymous boxes */
  wstyle *st;
  struct wbox *parent, *first, *last, *next;
  float x, y, w, h;                          /* border box, relative to the document */
  float m[4], b[4], p[4];                    /* used margin, border, padding: top right bottom left */
  char *text; int tlen;                      /* BX_TEXT: the text after white-space processing */
  wfrag *frags; int nfrags, cfrags;          /* block boxes with inline content */
  float min_content, max_content; int sized; /* intrinsic widths, cached */
  int list_index;                            /* list items: the ordinal */
  int col, row, colspan, rowspan;            /* table cells */
  float baseline;                            /* inline-block: the first line's baseline */
  float img_w, img_h;                        /* replaced elements: intrinsic size */
  unsigned *img; int iw, ih;                 /* decoded image pixels, if any */
};

typedef struct wlayout {
  wbox *root;
  float width, height;                       /* viewport width, document height */
  float vw, vh;
  struct larena *arena;                      /* layout.c: all the boxes live here */
  /* text selection: positions in the document-order list of text fragments */
  struct wfragref { wbox *blk; int idx; } *order; int norder;
  int sel_a, sel_ao, sel_b, sel_bo;          /* start and end: fragment and byte offset; sel_a < 0: none */
} wlayout;
wlayout *layout_document(wdoc *d, float vw, float vh);
void layout_free(wlayout *l);
wbox *layout_hit(wlayout *l, float x, float y);           /* the innermost box under a point */
wnode *layout_hit_node(wlayout *l, float x, float y);     /* the element under a point */
void layout_dump(wlayout *l, wbuf *out);
int layout_node_rect(wlayout *l, wnode *n, float r[4]);   /* union of the node's boxes */
int layout_text_pos(wlayout *l, float x, float y, int *frag, int *off); /* the text position nearest a point */
char *layout_selection_text(wlayout *l, int *len);       /* the selected text, malloc'd (NULL: none) */
void layout_select_word(wlayout *l, int frag, int off);
/* The selection as text nodes and byte offsets, so that it survives a new layout. */
int layout_sel_save(wlayout *l, wnode **an, int *ao, wnode **bn, int *bo);
void layout_sel_restore(wlayout *l, wnode *an, int ao, wnode *bn, int bo);

/* -------------------------------------------------------------------- paint */
/* Paint the part of the document from (sx, sy) on, into the surface. */
void paint_document(wlayout *l, gfx_surface *g, float sx, float sy);

/* ---------------------------------------------------------------------- net */
typedef struct wresp {
  int status;                                /* HTTP status, 200 for files; 0 on failure */
  char *url;                                 /* final URL after redirects */
  char *content_type, *charset;
  char *body; int len;
  char *error;                               /* a message when status is 0 */
} wresp;
int net_fetch(const char *url, wresp *out);  /* 0 ok (any HTTP status), -1 failed */
void net_resp_free(wresp *r);
char *url_resolve(const char *base, const char *rel);
int url_split(const char *url, char *scheme, int ns, char *host, int nh, int *port, const char **path);

/* ------------------------------------------------------------------- script */
/* script.c: run the page's scripts. The host gives a callback for console output. */
int script_init(wdoc *d, void (*print)(void *ctx, int level, const char *s, int n), void *ctx,
                float vw, float vh);
int script_run_pending(wdoc *d);             /* runs scripts not yet run, in document order */
int script_dispatch(wdoc *d, wnode *target, const char *type, float x, float y, int button, int key,
                    unsigned cp, int mods);  /* 1 if a handler called preventDefault */
int script_timers(wdoc *d, double now_ms);   /* run due timers; returns ms until the next, -1 none */
void script_fire(wdoc *d, const char *type); /* DOMContentLoaded, load on window/document */
void script_free(wdoc *d);
void script_set_layout_hook(wdoc *d, wlayout *(*get)(void *ctx), void *ctx); /* for getBoundingClientRect */
char *script_take_navigation(wdoc *d);       /* a URL a script asked to go to ("reload:", "back:", "forward:"), malloc'd */
float script_take_scroll(wdoc *d);           /* a scroll position a script asked for, -1 none */

/* ---------------------------------------------------------------- utilities */
double web_now_ms(void);

#endif
