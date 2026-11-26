/*
 * sane_brmfc.c - SANE backend "brmfc" for the Brother MFC-L2700DN.
 *
 * Thin SANE wrapper around the protocol core in brmfc_core.c.
 * Loaded by the SANE dll meta-backend as libsane-brmfc.so.1, which looks up
 * the entry points as sane_brmfc_*.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <sane/sane.h>

#include "brmfc.h"
#include "brmfc_internal.h"

#define EXPORT __attribute__((visibility("default")))
#define BUILD 1
#define MM_PER_INCH 25.4

/* ----------------------------------------------------------------------- */
/* option table                                                            */
/* ----------------------------------------------------------------------- */

enum {
    OPT_NUM_OPTS = 0,
    OPT_MODE_GROUP,
    OPT_MODE,
    OPT_SOURCE,
    OPT_ADF_AUTO,
    OPT_RESOLUTION,
    OPT_ENHANCE_GROUP,
    OPT_BRIGHTNESS,
    OPT_CONTRAST,
    OPT_GEOMETRY_GROUP,
    OPT_TL_X,
    OPT_TL_Y,
    OPT_BR_X,
    OPT_BR_Y,
    NUM_OPTIONS
};

static SANE_String_Const mode_list[] = {SANE_VALUE_SCAN_MODE_LINEART, SANE_VALUE_SCAN_MODE_HALFTONE,
                                        SANE_VALUE_SCAN_MODE_GRAY, SANE_VALUE_SCAN_MODE_COLOR, NULL};
static const br_mode mode_values[] = {BR_MODE_LINEART, BR_MODE_HALFTONE, BR_MODE_GRAY,
                                      BR_MODE_COLOR};

#define SRC_FLATBED "Flatbed"
#define SRC_ADF "Automatic Document Feeder"
static SANE_String_Const source_list[] = {SRC_FLATBED, SRC_ADF, NULL};
static SANE_String_Const source_list_fb_only[] = {SRC_FLATBED, NULL};

static SANE_Word resolution_list[BR_NUM_RESOLUTIONS + 1];

static const SANE_Range percent_range = {-50, 50, 1};
static const SANE_Range x_range = {0, SANE_FIX(BR_FB_WIDTH_MM), 0};
static const SANE_Range y_range_fb = {0, SANE_FIX(BR_FB_HEIGHT_MM), 0};
static const SANE_Range y_range_adf = {0, SANE_FIX(BR_ADF_HEIGHT_MM), 0};

typedef union {
    SANE_Word w;
    SANE_String s;
} option_value;

typedef struct handle {
    struct handle *next;
    br_dev *dev;
    SANE_Option_Descriptor opt[NUM_OPTIONS];
    option_value val[NUM_OPTIONS];
    int scanning;  /* between sane_start and EOF/cancel */
    volatile int cancelled; /* sane_cancel since the last sane_start */
    int have_frame;
    br_frame frame;
} handle;

/* ----------------------------------------------------------------------- */
/* device list                                                             */
/* ----------------------------------------------------------------------- */

typedef struct {
    SANE_Device sane;
    char name[64];
    char model[64];
    uint8_t bus, addr;
    const br_model *m;
} known_dev;

static libusb_context *ctx;
static known_dev *devs;
static int n_devs;
static const SANE_Device **dev_list;
static handle *open_handles;

static void read_config(void)
{
    /* brmfc.conf: lines "usb 0x04f9 0x0331 [model name]" add untested models */
    const char *dirs = getenv("SANE_CONFIG_DIR");
    char path[1024];
    FILE *f = NULL;
    if (dirs) {
        char *copy = strdup(dirs), *save = NULL;
        for (char *d = strtok_r(copy, ":", &save); d && !f; d = strtok_r(NULL, ":", &save)) {
            snprintf(path, sizeof path, "%s/brmfc.conf", d);
            f = fopen(path, "r");
        }
        free(copy);
    }
    if (!f)
        f = fopen("/etc/sane.d/brmfc.conf", "r");
    if (!f)
        return;
    char line[256];
    while (fgets(line, sizeof line, f)) {
        unsigned vid, pid;
        char name[128] = "";
        char *p = line;
        while (isspace((unsigned char)*p))
            p++;
        if (*p == '#' || !*p)
            continue;
        if (sscanf(p, "usb %x %x %127[^\n]", &vid, &pid, name) >= 2 && vid == BR_VENDOR_ID) {
            br_add_model((uint16_t)pid, name);
            br_log(2, "config: added 0x%04x %s", pid, name);
        }
    }
    fclose(f);
}

static void free_dev_list(void)
{
    free(devs);
    free(dev_list);
    devs = NULL;
    dev_list = NULL;
    n_devs = 0;
}

static SANE_Status probe_devices(void)
{
    libusb_device **list;
    ssize_t n = libusb_get_device_list(ctx, &list);
    if (n < 0)
        return SANE_STATUS_IO_ERROR;
    free_dev_list();
    devs = calloc((size_t)n + 1, sizeof *devs);
    dev_list = calloc((size_t)n + 1, sizeof *dev_list);
    if (!devs || !dev_list) {
        libusb_free_device_list(list, 1);
        free_dev_list();
        return SANE_STATUS_NO_MEM;
    }
    for (ssize_t i = 0; i < n; i++) {
        struct libusb_device_descriptor dd;
        if (libusb_get_device_descriptor(list[i], &dd) || dd.idVendor != BR_VENDOR_ID)
            continue;
        const br_model *m = br_lookup_model(dd.idProduct);
        if (!m)
            continue;
        known_dev *k = &devs[n_devs];
        k->bus = libusb_get_bus_number(list[i]);
        k->addr = libusb_get_device_address(list[i]);
        k->m = m;
        snprintf(k->name, sizeof k->name, "libusb:%03u:%03u", k->bus, k->addr);
        snprintf(k->model, sizeof k->model, "%s%s", m->name, m->tested ? "" : " (untested)");
        k->sane.name = k->name;
        k->sane.vendor = "Brother";
        k->sane.model = k->model;
        k->sane.type = "flatbed scanner";
        dev_list[n_devs] = &k->sane;
        br_log(2, "found %s at %s", m->name, k->name);
        n_devs++;
    }
    libusb_free_device_list(list, 1);
    return SANE_STATUS_GOOD;
}

/* ----------------------------------------------------------------------- */
/* helpers                                                                 */
/* ----------------------------------------------------------------------- */

static SANE_Status to_sane(br_status s)
{
    switch (s) {
    case BR_OK: return SANE_STATUS_GOOD;
    case BR_EOF: return SANE_STATUS_EOF;
    case BR_ERR_NOMEM: return SANE_STATUS_NO_MEM;
    case BR_ERR_INVAL: return SANE_STATUS_INVAL;
    case BR_ERR_BUSY: return SANE_STATUS_DEVICE_BUSY;
    case BR_ERR_NO_DOCS: return SANE_STATUS_NO_DOCS;
    case BR_ERR_JAMMED: return SANE_STATUS_JAMMED;
    case BR_ERR_COVER_OPEN: return SANE_STATUS_COVER_OPEN;
    case BR_ERR_CANCELLED: return SANE_STATUS_CANCELLED;
    case BR_ERR_ACCESS: return SANE_STATUS_ACCESS_DENIED;
    case BR_ERR_NOT_FOUND: return SANE_STATUS_INVAL;
    default: return SANE_STATUS_IO_ERROR;
    }
}

static int string_index(SANE_String_Const const *list, const char *s)
{
    for (int i = 0; list[i]; i++)
        if (strcmp(list[i], s) == 0)
            return i;
    return -1;
}

static void params_from_options(const handle *h, br_params *p)
{
    int mi = string_index(mode_list, h->val[OPT_MODE].s);
    p->mode = mode_values[mi < 0 ? 3 : mi];
    p->source = strcmp(h->val[OPT_SOURCE].s, SRC_ADF) == 0 ? BR_SRC_ADF : BR_SRC_FLATBED;
    p->resolution = h->val[OPT_RESOLUTION].w;
    p->brightness = h->val[OPT_BRIGHTNESS].w;
    p->adf_auto_length = h->val[OPT_ADF_AUTO].w;
    p->contrast = h->val[OPT_CONTRAST].w;
    double x0 = SANE_UNFIX(h->val[OPT_TL_X].w), x1 = SANE_UNFIX(h->val[OPT_BR_X].w);
    double y0 = SANE_UNFIX(h->val[OPT_TL_Y].w), y1 = SANE_UNFIX(h->val[OPT_BR_Y].w);
    /* frontends may hand us swapped corners */
    p->tl_x = x0 < x1 ? x0 : x1;
    p->br_x = x0 < x1 ? x1 : x0;
    p->tl_y = y0 < y1 ? y0 : y1;
    p->br_y = y0 < y1 ? y1 : y0;
}

static void update_option_state(handle *h)
{
    int bw = strcmp(h->val[OPT_MODE].s, SANE_VALUE_SCAN_MODE_LINEART) == 0 ||
             strcmp(h->val[OPT_MODE].s, SANE_VALUE_SCAN_MODE_HALFTONE) == 0;
    for (int o = OPT_BRIGHTNESS; o <= OPT_CONTRAST; o++) {
        if (bw)
            h->opt[o].cap &= ~SANE_CAP_INACTIVE;
        else
            h->opt[o].cap |= SANE_CAP_INACTIVE;
    }
    int adf = strcmp(h->val[OPT_SOURCE].s, SRC_ADF) == 0;
    if (adf)
        h->opt[OPT_ADF_AUTO].cap &= ~SANE_CAP_INACTIVE;
    else
        h->opt[OPT_ADF_AUTO].cap |= SANE_CAP_INACTIVE;
    const SANE_Range *yr = adf ? &y_range_adf : &y_range_fb;
    h->opt[OPT_TL_Y].constraint.range = yr;
    h->opt[OPT_BR_Y].constraint.range = yr;
    for (int o = OPT_TL_Y; o <= OPT_BR_Y; o += 2) {
        if (h->val[o].w > yr->max)
            h->val[o].w = yr->max;
    }
}

static void init_options(handle *h, int has_adf)
{
    SANE_Option_Descriptor *o = h->opt;
    memset(o, 0, sizeof h->opt);
    for (int i = 0; i < NUM_OPTIONS; i++) {
        o[i].size = sizeof(SANE_Word);
        o[i].cap = SANE_CAP_SOFT_SELECT | SANE_CAP_SOFT_DETECT;
    }

    o[OPT_NUM_OPTS].name = SANE_NAME_NUM_OPTIONS;
    o[OPT_NUM_OPTS].title = "Number of options";
    o[OPT_NUM_OPTS].desc = "Read-only option that specifies how many options a specific device supports.";
    o[OPT_NUM_OPTS].type = SANE_TYPE_INT;
    o[OPT_NUM_OPTS].cap = SANE_CAP_SOFT_DETECT;
    h->val[OPT_NUM_OPTS].w = NUM_OPTIONS;

    o[OPT_MODE_GROUP].name = "";
    o[OPT_MODE_GROUP].title = "Scan Mode";
    o[OPT_MODE_GROUP].type = SANE_TYPE_GROUP;
    o[OPT_MODE_GROUP].cap = 0;
    o[OPT_MODE_GROUP].size = 0;

    o[OPT_MODE].name = SANE_NAME_SCAN_MODE;
    o[OPT_MODE].title = "Scan mode";
    o[OPT_MODE].desc = "Lineart: black & white. Halftone: error-diffusion dither. "
                       "Gray: 8-bit gray. Color: 24-bit colour (lossless).";
    o[OPT_MODE].type = SANE_TYPE_STRING;
    o[OPT_MODE].size = 16;
    o[OPT_MODE].constraint_type = SANE_CONSTRAINT_STRING_LIST;
    o[OPT_MODE].constraint.string_list = mode_list;
    h->val[OPT_MODE].s = strdup(SANE_VALUE_SCAN_MODE_COLOR);

    o[OPT_SOURCE].name = SANE_NAME_SCAN_SOURCE;
    o[OPT_SOURCE].title = "Scan source";
    o[OPT_SOURCE].desc = "Selects the scan source (flatbed glass or document feeder).";
    o[OPT_SOURCE].type = SANE_TYPE_STRING;
    o[OPT_SOURCE].size = 32;
    o[OPT_SOURCE].constraint_type = SANE_CONSTRAINT_STRING_LIST;
    o[OPT_SOURCE].constraint.string_list = has_adf ? source_list : source_list_fb_only;
    h->val[OPT_SOURCE].s = strdup(SRC_FLATBED);

    o[OPT_ADF_AUTO].name = "adf-auto-length";
    o[OPT_ADF_AUTO].title = "Detect page length";
    o[OPT_ADF_AUTO].desc = "Document feeder: end each page where the paper ends instead of "
                           "filling it up with white to the selected scan length.";
    o[OPT_ADF_AUTO].type = SANE_TYPE_BOOL;
    o[OPT_ADF_AUTO].cap |= SANE_CAP_ADVANCED;
    h->val[OPT_ADF_AUTO].w = SANE_TRUE;

    o[OPT_RESOLUTION].name = SANE_NAME_SCAN_RESOLUTION;
    o[OPT_RESOLUTION].title = "Scan resolution";
    o[OPT_RESOLUTION].desc = "Resolution in dpi. Optical limit is 600 dpi across; along the "
                             "page 1200 dpi (gray/lineart) or 2400 dpi (colour). Higher values "
                             "are interpolated.";
    o[OPT_RESOLUTION].type = SANE_TYPE_INT;
    o[OPT_RESOLUTION].unit = SANE_UNIT_DPI;
    o[OPT_RESOLUTION].constraint_type = SANE_CONSTRAINT_WORD_LIST;
    o[OPT_RESOLUTION].constraint.word_list = resolution_list;
    h->val[OPT_RESOLUTION].w = 300;

    o[OPT_ENHANCE_GROUP].name = "";
    o[OPT_ENHANCE_GROUP].title = "Enhancement";
    o[OPT_ENHANCE_GROUP].type = SANE_TYPE_GROUP;
    o[OPT_ENHANCE_GROUP].cap = 0;
    o[OPT_ENHANCE_GROUP].size = 0;

    o[OPT_BRIGHTNESS].name = SANE_NAME_BRIGHTNESS;
    o[OPT_BRIGHTNESS].title = "Brightness";
    o[OPT_BRIGHTNESS].desc = "Brightness (lineart and halftone modes, applied by the scanner).";
    o[OPT_BRIGHTNESS].type = SANE_TYPE_INT;
    o[OPT_BRIGHTNESS].unit = SANE_UNIT_PERCENT;
    o[OPT_BRIGHTNESS].constraint_type = SANE_CONSTRAINT_RANGE;
    o[OPT_BRIGHTNESS].constraint.range = &percent_range;
    h->val[OPT_BRIGHTNESS].w = 0;

    o[OPT_CONTRAST].name = SANE_NAME_CONTRAST;
    o[OPT_CONTRAST].title = "Contrast";
    o[OPT_CONTRAST].desc = "Contrast (lineart and halftone modes, applied by the scanner).";
    o[OPT_CONTRAST].type = SANE_TYPE_INT;
    o[OPT_CONTRAST].unit = SANE_UNIT_PERCENT;
    o[OPT_CONTRAST].constraint_type = SANE_CONSTRAINT_RANGE;
    o[OPT_CONTRAST].constraint.range = &percent_range;
    h->val[OPT_CONTRAST].w = 0;

    o[OPT_GEOMETRY_GROUP].name = "";
    o[OPT_GEOMETRY_GROUP].title = "Geometry";
    o[OPT_GEOMETRY_GROUP].type = SANE_TYPE_GROUP;
    o[OPT_GEOMETRY_GROUP].cap = 0;
    o[OPT_GEOMETRY_GROUP].size = 0;

    static const struct {
        int opt;
        const char *name, *title, *desc;
    } geo[] = {
        {OPT_TL_X, SANE_NAME_SCAN_TL_X, "Top-left x", "Top-left x position of scan area."},
        {OPT_TL_Y, SANE_NAME_SCAN_TL_Y, "Top-left y", "Top-left y position of scan area."},
        {OPT_BR_X, SANE_NAME_SCAN_BR_X, "Bottom-right x", "Bottom-right x position of scan area."},
        {OPT_BR_Y, SANE_NAME_SCAN_BR_Y, "Bottom-right y", "Bottom-right y position of scan area."},
    };
    for (int i = 0; i < 4; i++) {
        SANE_Option_Descriptor *g = &o[geo[i].opt];
        g->name = geo[i].name;
        g->title = geo[i].title;
        g->desc = geo[i].desc;
        g->type = SANE_TYPE_FIXED;
        g->unit = SANE_UNIT_MM;
        g->constraint_type = SANE_CONSTRAINT_RANGE;
        g->constraint.range = (geo[i].opt == OPT_TL_X || geo[i].opt == OPT_BR_X) ? &x_range
                                                                                : &y_range_fb;
    }
    h->val[OPT_TL_X].w = 0;
    h->val[OPT_TL_Y].w = 0;
    h->val[OPT_BR_X].w = x_range.max;
    h->val[OPT_BR_Y].w = y_range_fb.max;
    update_option_state(h);
}

/* ----------------------------------------------------------------------- */
/* SANE entry points                                                       */
/* ----------------------------------------------------------------------- */

EXPORT SANE_Status sane_brmfc_init(SANE_Int *version_code, SANE_Auth_Callback authorize)
{
    (void)authorize;
    br_debug_init();
    br_log(1, "brmfc backend version 1.0.%d", BUILD);
    if (version_code)
        *version_code = SANE_VERSION_CODE(SANE_CURRENT_MAJOR, SANE_CURRENT_MINOR, BUILD);
    for (int i = 0; i < BR_NUM_RESOLUTIONS; i++)
        resolution_list[i + 1] = br_resolutions[i];
    resolution_list[0] = BR_NUM_RESOLUTIONS;
    if (!ctx && libusb_init(&ctx) != 0)
        return SANE_STATUS_IO_ERROR;
    read_config();
    return SANE_STATUS_GOOD;
}

EXPORT void sane_brmfc_close(SANE_Handle hd);

EXPORT void sane_brmfc_exit(void)
{
    while (open_handles)
        sane_brmfc_close(open_handles);
    free_dev_list();
    if (ctx)
        libusb_exit(ctx);
    ctx = NULL;
}

EXPORT SANE_Status sane_brmfc_get_devices(const SANE_Device ***device_list, SANE_Bool local_only)
{
    (void)local_only;
    if (!ctx)
        return SANE_STATUS_INVAL;
    SANE_Status s = probe_devices();
    if (s)
        return s;
    *device_list = dev_list;
    return SANE_STATUS_GOOD;
}

EXPORT SANE_Status sane_brmfc_open(SANE_String_Const name, SANE_Handle *hd)
{
    if (!ctx)
        return SANE_STATUS_INVAL;
    SANE_Status s = probe_devices();
    if (s)
        return s;
    const known_dev *k = NULL;
    for (int i = 0; i < n_devs; i++)
        if (!name || !*name || strcmp(name, devs[i].name) == 0) {
            k = &devs[i];
            break;
        }
    if (!k)
        return SANE_STATUS_INVAL;

    libusb_device **list, *udev = NULL;
    ssize_t n = libusb_get_device_list(ctx, &list);
    for (ssize_t i = 0; i < n; i++)
        if (libusb_get_bus_number(list[i]) == k->bus && libusb_get_device_address(list[i]) == k->addr)
            udev = list[i];
    if (!udev) {
        libusb_free_device_list(list, 1);
        return SANE_STATUS_INVAL;
    }
    handle *h = calloc(1, sizeof *h);
    if (!h) {
        libusb_free_device_list(list, 1);
        return SANE_STATUS_NO_MEM;
    }
    br_status bs = br_open(udev, k->m, &h->dev);
    libusb_free_device_list(list, 1);
    if (bs) {
        free(h);
        return to_sane(bs);
    }
    init_options(h, k->m->has_adf);
    h->next = open_handles;
    open_handles = h;
    *hd = h;
    return SANE_STATUS_GOOD;
}

EXPORT void sane_brmfc_close(SANE_Handle hd)
{
    handle *h = hd, **pp = &open_handles;
    while (*pp && *pp != h)
        pp = &(*pp)->next;
    if (!*pp)
        return;
    *pp = h->next;
    br_close(h->dev);
    free(h->val[OPT_MODE].s);
    free(h->val[OPT_SOURCE].s);
    free(h);
}

EXPORT const SANE_Option_Descriptor *sane_brmfc_get_option_descriptor(SANE_Handle hd, SANE_Int n)
{
    handle *h = hd;
    if (n < 0 || n >= NUM_OPTIONS)
        return NULL;
    return &h->opt[n];
}

EXPORT SANE_Status sane_brmfc_control_option(SANE_Handle hd, SANE_Int n, SANE_Action action,
                                             void *value, SANE_Int *info)
{
    handle *h = hd;
    if (info)
        *info = 0;
    if (n < 0 || n >= NUM_OPTIONS)
        return SANE_STATUS_INVAL;
    SANE_Option_Descriptor *o = &h->opt[n];
    if (o->type == SANE_TYPE_GROUP)
        return SANE_STATUS_INVAL;

    if (action == SANE_ACTION_GET_VALUE) {
        if (o->type == SANE_TYPE_STRING)
            strcpy(value, h->val[n].s);
        else
            *(SANE_Word *)value = h->val[n].w;
        return SANE_STATUS_GOOD;
    }
    if (action != SANE_ACTION_SET_VALUE)
        return SANE_STATUS_UNSUPPORTED;
    if (h->scanning)
        return SANE_STATUS_DEVICE_BUSY;
    if (!SANE_OPTION_IS_SETTABLE(o->cap) || !SANE_OPTION_IS_ACTIVE(o->cap))
        return SANE_STATUS_INVAL;

    switch (o->constraint_type) {
    case SANE_CONSTRAINT_STRING_LIST: {
        int i = string_index(o->constraint.string_list, value);
        if (i < 0)
            return SANE_STATUS_INVAL;
        if (strcmp(h->val[n].s, value) != 0) {
            free(h->val[n].s);
            h->val[n].s = strdup(o->constraint.string_list[i]);
            /* feeder: default to its full length if the area was the whole glass */
            if (n == OPT_SOURCE && strcmp(h->val[n].s, SRC_ADF) == 0 &&
                h->val[OPT_BR_Y].w == y_range_fb.max)
                h->val[OPT_BR_Y].w = y_range_adf.max;
            update_option_state(h);
            if (info)
                *info |= SANE_INFO_RELOAD_OPTIONS | SANE_INFO_RELOAD_PARAMS;
        }
        return SANE_STATUS_GOOD;
    }
    case SANE_CONSTRAINT_WORD_LIST: {
        SANE_Word v = *(SANE_Word *)value, best = o->constraint.word_list[1];
        for (int i = 1; i <= o->constraint.word_list[0]; i++) {
            SANE_Word c = o->constraint.word_list[i];
            if (abs(c - v) < abs(best - v))
                best = c;
        }
        if (best != v) {
            *(SANE_Word *)value = best;
            if (info)
                *info |= SANE_INFO_INEXACT;
        }
        h->val[n].w = best;
        if (info)
            *info |= SANE_INFO_RELOAD_PARAMS;
        return SANE_STATUS_GOOD;
    }
    case SANE_CONSTRAINT_RANGE: {
        SANE_Word v = *(SANE_Word *)value;
        const SANE_Range *r = o->constraint.range;
        SANE_Word c = v < r->min ? r->min : v > r->max ? r->max : v;
        if (c != v) {
            *(SANE_Word *)value = c;
            if (info)
                *info |= SANE_INFO_INEXACT;
        }
        h->val[n].w = c;
        if (info)
            *info |= SANE_INFO_RELOAD_PARAMS;
        return SANE_STATUS_GOOD;
    }
    case SANE_CONSTRAINT_NONE:
        if (o->type != SANE_TYPE_BOOL)
            return SANE_STATUS_INVAL;
        h->val[n].w = *(SANE_Word *)value ? SANE_TRUE : SANE_FALSE;
        if (info)
            *info |= SANE_INFO_RELOAD_PARAMS;
        return SANE_STATUS_GOOD;
    default:
        return SANE_STATUS_INVAL;
    }
}

EXPORT SANE_Status sane_brmfc_get_parameters(SANE_Handle hd, SANE_Parameters *params)
{
    handle *h = hd;
    br_frame f;
    if (h->have_frame) {
        f = h->frame; /* exact values of the running scan */
    } else {
        br_params p;
        params_from_options(h, &p);
        if (br_compute_frame(&p, &f))
            memset(&f, 0, sizeof f);
    }
    params->format = f.channels == 3 ? SANE_FRAME_RGB : SANE_FRAME_GRAY;
    params->last_frame = SANE_TRUE;
    params->bytes_per_line = f.bytes_per_line;
    params->pixels_per_line = f.pixels_per_line;
    params->lines = f.lines;
    params->depth = f.depth;
    return SANE_STATUS_GOOD;
}

EXPORT SANE_Status sane_brmfc_start(SANE_Handle hd)
{
    handle *h = hd;
    br_params p;
    params_from_options(h, &p);
    h->have_frame = 0;
    h->cancelled = 0;
    br_status s = br_start(h->dev, &p, &h->frame);
    if (s) {
        br_log(1, "start failed: %s", br_strstatus(s));
        h->scanning = 0;
        return to_sane(s);
    }
    h->have_frame = 1;
    h->scanning = 1;
    return SANE_STATUS_GOOD;
}

EXPORT SANE_Status sane_brmfc_read(SANE_Handle hd, SANE_Byte *data, SANE_Int max, SANE_Int *len)
{
    handle *h = hd;
    size_t got = 0;
    *len = 0;
    if (!h->scanning)
        return h->cancelled ? SANE_STATUS_CANCELLED : SANE_STATUS_EOF;
    br_status s = br_read(h->dev, data, (size_t)max, &got);
    *len = (SANE_Int)got;
    if (s == BR_EOF) {
        h->scanning = 0;
        h->have_frame = 0;
        return got ? SANE_STATUS_GOOD : SANE_STATUS_EOF;
    }
    if (s) {
        h->scanning = 0;
        h->have_frame = 0;
        return to_sane(s);
    }
    return SANE_STATUS_GOOD;
}

EXPORT void sane_brmfc_cancel(SANE_Handle hd)
{
    handle *h = hd;
    h->cancelled = 1;
    /* scanimage calls this from a signal handler: only flag while I/O runs */
    if (br_in_io(h->dev)) {
        br_request_cancel(h->dev);
        return;
    }
    h->scanning = 0;
    h->have_frame = 0;
    br_cancel(h->dev);
}

EXPORT SANE_Status sane_brmfc_set_io_mode(SANE_Handle hd, SANE_Bool non_blocking)
{
    (void)hd;
    return non_blocking ? SANE_STATUS_UNSUPPORTED : SANE_STATUS_GOOD;
}

EXPORT SANE_Status sane_brmfc_get_select_fd(SANE_Handle hd, SANE_Int *fd)
{
    (void)hd;
    (void)fd;
    return SANE_STATUS_UNSUPPORTED;
}

/* For brmfc-scan --info (not exported from the shared library). */
br_dev *brmfc_handle_device(SANE_Handle hd)
{
    return ((handle *)hd)->dev;
}

EXPORT SANE_String_Const sane_brmfc_strstatus(SANE_Status status)
{
    static const char *const msg[] = {"Success", "Operation not supported", "Operation was cancelled",
                                      "Device busy", "Invalid argument", "End of file reached",
                                      "Document feeder jammed", "Document feeder out of documents",
                                      "Scanner cover is open", "Error during device I/O",
                                      "Out of memory", "Access to resource has been denied"};
    if ((unsigned)status < sizeof msg / sizeof msg[0])
        return msg[status];
    return "Unknown SANE status";
}
