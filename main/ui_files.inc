// ---------------------------------------------------------------- Files: файлы на кубике
// Подключается в ui.c (пользуется его цветами, шрифтами и помощниками).
// Список файлов карты (новые сверху), свайп влево по строке — красная «Delete»,
// касание JPG/PNG — картинка на весь экран, WAV/MP3 — проигрыватель.
// Чтение папки и распаковка картинок — в своей задаче (не держит экран); всё большое — в PSRAM.

#define FL_MAX        150
#define FL_ROW_H      92
#define FL_DEL_W      150
#define FL_IDLE_MS    (15 * 1000)
#define FL_VIEW_IDLE  (60 * 1000)
#define FL_IMG_MAX    (4 * 1024 * 1024)        // файл картинки больше — не открываем

typedef struct {
    char path[200];
    uint32_t size;
    time_t mt;
} fent_t;

static lv_obj_t *s_fl, *s_fl_box, *s_fl_msg, *s_fl_open;   // экран, список, надпись, строка с открытой «Delete»
static lv_obj_t *s_fv, *s_fv_msg;                           // просмотр картинки
static lv_obj_t *s_fp, *s_fp_time, *s_fp_len, *s_fp_bar, *s_fp_btn, *s_fp_vol;   // проигрыватель
static lv_timer_t *s_fl_tmr;
static fent_t *s_fe;                                        // PSRAM
static int s_fe_n;
static volatile int s_fl_job;                               // 0 нет, 1 читается папка, 2 картинка
static volatile int s_fl_done;                              // 1 папка прочитана, 2 картинка готова, -2 картинку не открыть
static volatile bool s_fl_cancel;
static char s_fl_img_path[200];
static char s_fl_img_err[48];
static uint16_t *s_fl_px;                                   // PSRAM: картинка RGB565
static int s_fl_pw, s_fl_ph;
static int s_fp_vol_shown = -1;
static uint32_t s_fp_vol_ms;

static bool fl_lock(void)
{
    __auto_type r = esp_lv_adapter_lock(-1);
    return _Generic((r), _Bool: (bool)(r), default: ((r) == ESP_OK));
}

static const char *fl_base(const char *p) { const char *b = strrchr(p, '/'); return b ? b + 1 : p; }

static bool fl_ext(const char *p, const char *e1, const char *e2)
{
    const char *d = strrchr(p, '.');
    if (!d) return false;
    return !strcasecmp(d + 1, e1) || (e2 && !strcasecmp(d + 1, e2));
}

static bool fl_skip(const char *n)
{
    return n[0] == '.' || !strcasecmp(n, "System Volume Information");
}

// ---- задача: папка и картинки
static void fl_add(const char *path, const struct stat *st)
{
    if (s_fe_n >= FL_MAX) {                          // полный список: заменяем самый старый, если этот новее
        int old = 0;
        for (int i = 1; i < s_fe_n; i++) if (s_fe[i].mt < s_fe[old].mt) old = i;
        if (st->st_mtime <= s_fe[old].mt) return;
        strlcpy(s_fe[old].path, path, sizeof(s_fe[old].path));
        s_fe[old].size = st->st_size;
        s_fe[old].mt = st->st_mtime;
        return;
    }
    fent_t *f = &s_fe[s_fe_n++];
    strlcpy(f->path, path, sizeof(f->path));
    f->size = st->st_size;
    f->mt = st->st_mtime;
}

static void fl_scan_dir(const char *dir, int depth, char *buf)
{
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d)) != NULL && !s_fl_cancel) {
        if (fl_skip(e->d_name)) continue;
        if (snprintf(buf, 256, "%s/%s", dir, e->d_name) >= 200) continue;
        struct stat st;
        if (stat(buf, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            if (depth == 0) {
                char *sub = heap_caps_malloc(256, MALLOC_CAP_SPIRAM);
                if (sub) { strlcpy(sub, buf, 256); fl_scan_dir(sub, 1, buf); heap_caps_free(sub); }
            }
        } else fl_add(buf, &st);
    }
    closedir(d);
}

static int fl_cmp(const void *a, const void *b)
{
    time_t x = ((const fent_t *)a)->mt, y = ((const fent_t *)b)->mt;
    return x < y ? 1 : x > y ? -1 : 0;
}

static uint8_t *fl_read(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = NULL;
    if (n > 0 && n <= FL_IMG_MAX) b = heap_caps_malloc(n, MALLOC_CAP_SPIRAM);
    if (b && fread(b, 1, n, f) != (size_t)n) { heap_caps_free(b); b = NULL; }
    fclose(f);
    if (b) *len = n;
    return b;
}

static bool fl_jpeg(uint8_t *in, size_t len)
{
    esp_jpeg_image_cfg_t cfg = { .indata = in, .indata_size = len, .out_format = JPEG_IMAGE_FORMAT_RGB565 };
    esp_jpeg_image_output_t info;
    if (esp_jpeg_get_image_info(&cfg, &info) != ESP_OK || !info.width || !info.height) {
        strlcpy(s_fl_img_err, "Can't open this picture", sizeof(s_fl_img_err));
        return false;
    }
    int sc = 0, w = info.width, h = info.height;
    while (sc < 3 && (w > 480 || h > 480)) { sc++; w = (info.width + (1 << sc) - 1) >> sc; h = (info.height + (1 << sc) - 1) >> sc; }
    size_t sz = (size_t)(w + 8) * (h + 8) * 2;
    uint16_t *px = heap_caps_malloc(sz, MALLOC_CAP_SPIRAM);
    if (!px) { strlcpy(s_fl_img_err, "Picture is too big", sizeof(s_fl_img_err)); return false; }
    cfg.out_scale = (esp_jpeg_image_scale_t)sc;
    cfg.outbuf = (uint8_t *)px;
    cfg.outbuf_size = sz;
    esp_jpeg_image_output_t out;
    if (esp_jpeg_decode(&cfg, &out) != ESP_OK) {
        heap_caps_free(px);
        strlcpy(s_fl_img_err, "Can't open this picture", sizeof(s_fl_img_err));   // например, progressive JPEG
        return false;
    }
    s_fl_px = px; s_fl_pw = out.width; s_fl_ph = out.height;
    return true;
}

static bool fl_png(uint8_t *in, size_t len)
{
    // ширина и высота — в заголовке IHDR; большие PNG не открываем (распаковка целиком в память)
    if (len < 24 || memcmp(in, "\x89PNG", 4)) { strlcpy(s_fl_img_err, "Can't open this picture", sizeof(s_fl_img_err)); return false; }
    uint32_t W = (in[16] << 24) | (in[17] << 16) | (in[18] << 8) | in[19];
    uint32_t H = (in[20] << 24) | (in[21] << 16) | (in[22] << 8) | in[23];
    if (!W || !H || W > 1024 || H > 1024) { strlcpy(s_fl_img_err, "PNG is too big (max 1024 px)", sizeof(s_fl_img_err)); return false; }
    lv_image_dsc_t src = { 0 };
    src.header.magic = LV_IMAGE_HEADER_MAGIC;
    src.header.cf = LV_COLOR_FORMAT_RAW;
    src.header.w = W; src.header.h = H;
    src.data = in; src.data_size = len;
    bool ok = false;
    if (!fl_lock()) return false;
    lv_image_decoder_dsc_t dd;
    if (lv_image_decoder_open(&dd, &src, NULL) == LV_RESULT_OK && dd.decoded) {
        const lv_draw_buf_t *db = dd.decoded;
        int sw = db->header.w, sh = db->header.h, stride = db->header.stride, cf = db->header.cf;
        int step = 1;
        while ((sw + step - 1) / step > 480 || (sh + step - 1) / step > 480) step++;
        int w = (sw + step - 1) / step, h = (sh + step - 1) / step;
        uint16_t *px = heap_caps_malloc((size_t)w * h * 2, MALLOC_CAP_SPIRAM);
        if (px && (cf == LV_COLOR_FORMAT_ARGB8888 || cf == LV_COLOR_FORMAT_XRGB8888 || cf == LV_COLOR_FORMAT_RGB565)) {
            uint32_t bg = s_light ? 255 : 0;
            for (int y = 0; y < h; y++) {
                const uint8_t *row = db->data + (size_t)y * step * stride;
                for (int x = 0; x < w; x++) {
                    uint16_t c;
                    if (cf == LV_COLOR_FORMAT_RGB565) c = ((const uint16_t *)row)[x * step];
                    else {
                        const uint8_t *p = row + x * step * 4;          // B G R A
                        uint32_t a = cf == LV_COLOR_FORMAT_ARGB8888 ? p[3] : 255;
                        uint32_t r = (p[2] * a + bg * (255 - a)) / 255;
                        uint32_t g = (p[1] * a + bg * (255 - a)) / 255;
                        uint32_t b = (p[0] * a + bg * (255 - a)) / 255;
                        c = ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3);
                    }
                    px[y * w + x] = c;
                }
            }
            s_fl_px = px; s_fl_pw = w; s_fl_ph = h; px = NULL;
            ok = true;
        }
        if (px) heap_caps_free(px);
        lv_image_decoder_close(&dd);
    }
    esp_lv_adapter_unlock();
    if (!ok) strlcpy(s_fl_img_err, "Can't open this picture", sizeof(s_fl_img_err));
    return ok;
}

static void fl_task(void *arg)
{
    int job = s_fl_job;
    if (job == 1) {
        if (!s_fe) s_fe = heap_caps_malloc(sizeof(fent_t) * FL_MAX, MALLOC_CAP_SPIRAM);
        s_fe_n = 0;
        char *buf = heap_caps_malloc(256, MALLOC_CAP_SPIRAM);
        if (s_fe && buf && storage_acquire()) {
            const char *root = storage_root();
            if (root) fl_scan_dir(root, 0, buf);
            storage_release();
            qsort(s_fe, s_fe_n, sizeof(fent_t), fl_cmp);
        }
        if (buf) heap_caps_free(buf);
        s_fl_done = 1;
    } else if (job == 2) {
        bool ok = false;
        s_fl_img_err[0] = 0;
        size_t len = 0;
        uint8_t *in = NULL;
        if (storage_acquire()) { in = fl_read(s_fl_img_path, &len); storage_release(); }
        if (!in) strlcpy(s_fl_img_err, "Can't read the file (max 4 MB)", sizeof(s_fl_img_err));
        else {
            ok = fl_ext(s_fl_img_path, "png", NULL) ? fl_png(in, len) : fl_jpeg(in, len);
            heap_caps_free(in);
        }
        s_fl_done = ok ? 2 : -2;
    }
    s_fl_job = 0;
    vTaskDelete(NULL);
}

static bool fl_start(int job)
{
    if (s_fl_job) return false;
    s_fl_job = job;
    s_fl_done = 0;
    s_fl_cancel = false;
    if (xTaskCreatePinnedToCore(fl_task, "files", 6144, NULL, 0, NULL, 1) != pdPASS) { s_fl_job = 0; return false; }
    return true;
}

// ---- просмотр картинки
// Пиксели принадлежат объекту картинки: удалится объект — освободятся и они.
typedef struct { lv_image_dsc_t dsc; uint16_t *px; } fv_img_t;

static void fv_img_del_cb(lv_event_t *e)
{
    fv_img_t *im = lv_event_get_user_data(e);
    if (!im) return;
    heap_caps_free(im->px);
    lv_free(im);
}

static void fl_orphan_free(void)                     // картинка дораспаковалась, когда смотреть уже закрыли
{
    if (s_fl_px && !s_fl_job) { heap_caps_free(s_fl_px); s_fl_px = NULL; }
}

static void fv_close(void)
{
    if (!s_fv) return;
    lv_obj_t *o = s_fv;
    s_fv = NULL; s_fv_msg = NULL;
    gone(o);                                          // картинка освобождается, когда объект удалится
}

static void fv_tap_cb(lv_event_t *e)
{
    if (s_gesture) { s_gesture = false; return; }
    fv_close();
}

static void fv_open(const char *path)
{
    if (s_fv || s_fl_job) return;
    fl_orphan_free();
    s_fv = lv_obj_create(s_fl);
    lv_obj_remove_style_all(s_fv);
    lv_obj_set_size(s_fv, 480, 480);
    lv_obj_set_style_bg_color(s_fv, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_fv, LV_OPA_COVER, 0);
    lv_obj_remove_flag(s_fv, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_fv, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_fv, press_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(s_fv, fv_tap_cb, LV_EVENT_SHORT_CLICKED, NULL);
    s_fv_msg = mk_label(s_fv, &font_cube_28, lv_color_hex(0xA1A1A6));
    lv_label_set_text(s_fv_msg, "Opening...");
    lv_obj_center(s_fv_msg);
    strlcpy(s_fl_img_path, path, sizeof(s_fl_img_path));
    if (!fl_start(2)) lv_label_set_text(s_fv_msg, "Busy, try again");
}

static void fv_ready(bool ok)
{
    if (!s_fv) { fl_orphan_free(); return; }          // закрыли раньше, чем открылась
    if (!ok) {
        lv_label_set_text(s_fv_msg, s_fl_img_err[0] ? s_fl_img_err : "Can't open this picture");
        return;
    }
    fv_img_t *im = lv_malloc(sizeof(fv_img_t));
    if (!im) { fl_orphan_free(); lv_label_set_text(s_fv_msg, "Not enough memory"); return; }
    lv_obj_add_flag(s_fv_msg, LV_OBJ_FLAG_HIDDEN);
    memset(im, 0, sizeof(*im));
    im->px = s_fl_px;
    s_fl_px = NULL;
    im->dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    im->dsc.header.cf = LV_COLOR_FORMAT_RGB565;
    im->dsc.header.w = s_fl_pw;
    im->dsc.header.h = s_fl_ph;
    im->dsc.header.stride = s_fl_pw * 2;
    im->dsc.data = (const uint8_t *)im->px;
    im->dsc.data_size = (uint32_t)s_fl_pw * s_fl_ph * 2;
    lv_obj_t *img = lv_image_create(s_fv);
    lv_obj_add_event_cb(img, fv_img_del_cb, LV_EVENT_DELETE, im);
    lv_image_set_src(img, &im->dsc);
    int m = s_fl_pw > s_fl_ph ? s_fl_pw : s_fl_ph;
    if (m > 480) {                                    // 1/8 ещё велика (фото 12+ Мп) — ужимаем при выводе
        lv_image_set_pivot(img, 0, 0);
        int k = 256 * 480 / m;
        lv_image_set_scale(img, k);
        lv_obj_set_pos(img, (480 - s_fl_pw * k / 256) / 2, (480 - s_fl_ph * k / 256) / 2);
    } else lv_obj_center(img);
    lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE);
}

// ---- проигрыватель
static void fmt_ms(char *b, size_t n, int s) { snprintf(b, n, "%d:%02d", s / 60, s % 60); }

static void fp_close(void)
{
    if (!s_fp) return;
    media_stop();
    lv_obj_t *o = s_fp;
    s_fp = NULL;
    gone(o);
}

static void fp_btn_cb(lv_event_t *e)
{
    if (media_playing()) media_pause(!media_paused());
    else if (s_fp) media_play((const char *)lv_obj_get_user_data(s_fp));
}

static void fp_close_cb(lv_event_t *e) { fp_close(); }

static void fp_refresh(void)
{
    if (!s_fp) return;
    char b[24];
    bool run = media_playing();
    int pos = media_pos_s(), len = media_len_s();
    if (media_failed()) {
        lv_label_set_text(s_fp_time, "0:00");
        lv_label_set_text(s_fp_len, "Can't play this file");
    } else {
        fmt_ms(b, sizeof(b), pos);
        lv_label_set_text(s_fp_time, b);
        if (len > 0) { char t[16]; fmt_ms(t, sizeof(t), len); snprintf(b, sizeof(b), "of %s", t); }
        else b[0] = 0;
        lv_label_set_text(s_fp_len, b);
    }
    lv_bar_set_value(s_fp_bar, len > 0 ? (pos * 1000 / len > 1000 ? 1000 : pos * 1000 / len) : 0, LV_ANIM_OFF);
    lv_label_set_text(lv_obj_get_child(s_fp_btn, 0), run && !media_paused() ? SYM_PAUSE : SYM_PLAY);
    int v = media_volume();
    if (v != s_fp_vol_shown) {
        s_fp_vol_shown = v;
        snprintf(b, sizeof(b), "Volume %d%%", v);
        lv_label_set_text(s_fp_vol, b);
    }
}

static lv_obj_t *fl_pill(lv_obj_t *p, const char *txt, lv_event_cb_t cb)
{
    lv_obj_t *b = mk_box(p);                          // как «Clear» в уведомлениях: справа сверху
    lv_obj_set_size(b, 150, 62);
    lv_obj_set_pos(b, 480 - 24 - 150, 22);
    lv_obj_set_style_radius(b, 31, 0);
    lv_obj_set_style_bg_color(b, C_CARD, 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(b, 14);
    lv_obj_add_event_cb(b, press_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(b, cb, LV_EVENT_SHORT_CLICKED, NULL);
    lv_obj_t *l = mk_label(b, &font_cube_28, C_TEXT);
    lv_label_set_text(l, txt);
    lv_obj_center(l);
    return b;
}

static void fp_del_cb(lv_event_t *e)
{
    void *p = lv_obj_get_user_data(lv_event_get_target(e));
    if (p) lv_free(p);
}

static void fp_open(const char *path)
{
    if (s_fp) return;
    s_fp = lv_obj_create(s_fl);
    lv_obj_remove_style_all(s_fp);
    lv_obj_set_size(s_fp, 480, 480);
    lv_obj_set_style_bg_color(s_fp, C_BG, 0);
    lv_obj_set_style_bg_opa(s_fp, LV_OPA_COVER, 0);
    lv_obj_remove_flag(s_fp, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_fp, LV_OBJ_FLAG_CLICKABLE);
    char *p = lv_malloc(strlen(path) + 1);            // путь — для «играть снова» после конца
    if (p) strcpy(p, path);
    lv_obj_set_user_data(s_fp, p);
    lv_obj_add_event_cb(s_fp, fp_del_cb, LV_EVENT_DELETE, NULL);

    lv_obj_t *h = mk_label(s_fp, &font_cube_28, C_GREY);
    lv_label_set_text(h, LV_SYMBOL_AUDIO "  Music");
    lv_obj_set_pos(h, 32, 38);
    fl_pill(s_fp, "Back", fp_close_cb);

    lv_obj_t *n = mk_label(s_fp, &font_cube_28, C_TEXT);   // одна строка; длинное имя — бегущей строкой
    lv_obj_set_size(n, 420, lv_font_get_line_height(&font_cube_28));
    lv_label_set_long_mode(n, LV_LABEL_LONG_SCROLL_CIRCULAR);
    char nm[200];
    strlcpy(nm, fl_base(path), sizeof(nm));
    char *dot = strrchr(nm, '.');
    if (dot && dot != nm) *dot = 0;                   // без «.mp3»
    lv_label_set_text(n, nm);
    lv_obj_align(n, LV_ALIGN_TOP_MID, 0, 116);

    s_fp_time = mk_label(s_fp, &font_clk_64, C_TEXT);
    lv_obj_align(s_fp_time, LV_ALIGN_TOP_MID, 0, 160);
    s_fp_len = mk_label(s_fp, &font_cube_20, C_GREY);
    lv_obj_align(s_fp_len, LV_ALIGN_TOP_MID, 0, 238);

    s_fp_bar = lv_bar_create(s_fp);
    lv_obj_remove_style_all(s_fp_bar);
    lv_obj_set_size(s_fp_bar, 360, 6);
    lv_obj_align(s_fp_bar, LV_ALIGN_TOP_MID, 0, 278);
    lv_bar_set_range(s_fp_bar, 0, 1000);
    lv_obj_set_style_radius(s_fp_bar, 3, 0);
    lv_obj_set_style_bg_color(s_fp_bar, C_LINE, 0);
    lv_obj_set_style_bg_opa(s_fp_bar, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(s_fp_bar, 3, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(s_fp_bar, C_IOS_RED, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(s_fp_bar, LV_OPA_COVER, LV_PART_INDICATOR);

    s_fp_btn = mk_box(s_fp);
    lv_obj_set_size(s_fp_btn, 110, 110);
    lv_obj_align(s_fp_btn, LV_ALIGN_TOP_MID, 0, 308);
    lv_obj_set_style_radius(s_fp_btn, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(s_fp_btn, C_CARD, 0);
    lv_obj_set_style_bg_opa(s_fp_btn, LV_OPA_COVER, 0);
    lv_obj_add_flag(s_fp_btn, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(s_fp_btn, 16);
    lv_obj_add_event_cb(s_fp_btn, press_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(s_fp_btn, fp_btn_cb, LV_EVENT_SHORT_CLICKED, NULL);
    lv_obj_t *ic = mk_label(s_fp_btn, &font_sym_56, C_STRONG);
    lv_label_set_text(ic, SYM_PAUSE);
    lv_obj_center(ic);

    s_fp_vol = mk_label(s_fp, &font_cube_20, C_DIM2);
    lv_obj_align(s_fp_vol, LV_ALIGN_TOP_MID, 0, 428);
    s_fp_vol_shown = -1;

    media_play(path);
    fp_refresh();
}


// ---- список
static void fl_close(void)
{
    if (!s_fl) return;
    s_fl_cancel = true;
    media_stop();
    if (s_fl_tmr) { lv_timer_delete(s_fl_tmr); s_fl_tmr = NULL; }
    lv_obj_t *o = s_fl;
    s_fl = NULL; s_fl_box = NULL; s_fl_msg = NULL; s_fl_open = NULL;
    s_fv = NULL; s_fv_msg = NULL; s_fp = NULL;
    gone(o);                                          // вложенные картинка/плеер удалятся вместе с ним
}

static void fl_close_cb(lv_event_t *e) { fl_close(); }

static void fl_size(char *b, size_t n, uint32_t s)
{
    if (s < 1024) snprintf(b, n, "%u B", (unsigned)s);
    else if (s < 1024 * 1024) snprintf(b, n, "%u KB", (unsigned)((s + 512) / 1024));
    else snprintf(b, n, "%u.%u MB", (unsigned)(s / 1048576), (unsigned)(s % 1048576 * 10 / 1048576));
}

static void fl_del_cb(lv_event_t *e)
{
    lv_obj_t *btn = lv_event_get_current_target(e);
    lv_obj_t *row = lv_obj_get_parent(btn);
    int i = (int)(intptr_t)lv_obj_get_user_data(row);
    if (i < 0 || i >= s_fe_n || !s_fe[i].path[0]) return;
    bool ok = false;
    if (storage_acquire()) {
        ok = unlink(s_fe[i].path) == 0;
        storage_release();
    }
    if (!ok) { lv_label_set_text(lv_obj_get_child(btn, 0), "Failed"); return; }
    usb_mtp_file_removed(s_fe[i].path);               // как удаление с сайта: компьютер тоже узнает
    storage_fs_changed();
    storage_update_usage();
    s_fe[i].path[0] = 0;
    if (s_fl_open == row) s_fl_open = NULL;
    gone(row);
    bool any = false;
    for (int k = 0; k < s_fe_n; k++) if (s_fe[k].path[0]) { any = true; break; }
    if (!any && s_fl_msg) { lv_label_set_text(s_fl_msg, "No files"); lv_obj_remove_flag(s_fl_msg, LV_OBJ_FLAG_HIDDEN); }
}

static void fl_item_cb(lv_event_t *e)
{
    lv_obj_t *row = lv_obj_get_parent(lv_event_get_current_target(e));
    if (lv_obj_get_scroll_x(row) > 4) { lv_obj_scroll_to_x(row, 0, LV_ANIM_ON); return; }   // «Delete» открыта — закрыть
    if (s_fl_open && s_fl_open != row) { lv_obj_scroll_to_x(s_fl_open, 0, LV_ANIM_ON); s_fl_open = NULL; return; }
    int i = (int)(intptr_t)lv_obj_get_user_data(row);
    if (i < 0 || i >= s_fe_n || !s_fe[i].path[0]) return;
    const char *p = s_fe[i].path;
    if (fl_ext(p, "jpg", "jpeg") || fl_ext(p, "png", NULL)) fv_open(p);
    else if (fl_ext(p, "mp3", "wav")) fp_open(p);
}

static void fl_row_scroll_cb(lv_event_t *e)
{
    lv_obj_t *row = lv_event_get_current_target(e);
    if (lv_obj_get_scroll_x(row) > FL_DEL_W / 2) {       // открыли «Delete» — у другой строки закрыть
        if (s_fl_open && s_fl_open != row) lv_obj_scroll_to_x(s_fl_open, 0, LV_ANIM_ON);
        s_fl_open = row;
    } else if (s_fl_open == row) s_fl_open = NULL;
}

static void fl_fill(void)
{
    if (!s_fl_box) return;
    lv_obj_clean(s_fl_box);
    s_fl_open = NULL;
    if (s_fe_n == 0) {
        lv_label_set_text(s_fl_msg, storage_root() ? "No files" : "Files are with the computer");
        lv_obj_remove_flag(s_fl_msg, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    lv_obj_add_flag(s_fl_msg, LV_OBJ_FLAG_HIDDEN);
    for (int i = 0; i < s_fe_n; i++) {
        fent_t *f = &s_fe[i];
        bool media = fl_ext(f->path, "jpg", "jpeg") || fl_ext(f->path, "png", NULL) || fl_ext(f->path, "mp3", "wav");
        lv_obj_t *row = mk_box(s_fl_box);                // строка листается вбок: справа спрятана «Delete»
        lv_obj_set_size(row, 440, FL_ROW_H);
        lv_obj_add_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_scroll_dir(row, LV_DIR_HOR);
        lv_obj_set_scrollbar_mode(row, LV_SCROLLBAR_MODE_OFF);
        lv_obj_set_scroll_snap_x(row, LV_SCROLL_SNAP_END);
        lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLL_ELASTIC | LV_OBJ_FLAG_SCROLL_MOMENTUM);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_style_pad_column(row, 0, 0);
        lv_obj_set_user_data(row, (void *)(intptr_t)i);
        lv_obj_add_event_cb(row, fl_row_scroll_cb, LV_EVENT_SCROLL_END, NULL);

        lv_obj_t *it = mk_box(row);
        lv_obj_set_size(it, 440, FL_ROW_H);
        lv_obj_add_flag(it, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SNAPPABLE);
        lv_obj_add_event_cb(it, fl_item_cb, LV_EVENT_SHORT_CLICKED, NULL);
        lv_obj_set_style_border_side(it, LV_BORDER_SIDE_BOTTOM, 0);
        lv_obj_set_style_border_width(it, 1, 0);
        lv_obj_set_style_border_color(it, C_LINE, 0);
        lv_obj_t *n = mk_label(it, &font_cube_28, media ? C_TEXT : C_MSG);
        lv_obj_set_size(n, 416, lv_font_get_line_height(&font_cube_28));   // одна строка, хвост — «...»
        lv_obj_set_style_text_align(n, LV_TEXT_ALIGN_LEFT, 0);
        lv_label_set_long_mode(n, LV_LABEL_LONG_DOT);
        lv_label_set_text(n, fl_base(f->path));
        lv_obj_set_pos(n, 12, 12);
        char sz[16], dt[24], b[48];
        fl_size(sz, sizeof(sz), f->size);
        struct tm tm;
        localtime_r(&f->mt, &tm);
        strftime(dt, sizeof(dt), "%d %b %Y, %H:%M", &tm);
        snprintf(b, sizeof(b), "%s  \xC2\xB7  %s", sz, dt);
        lv_obj_t *m = mk_label(it, &font_cube_20, C_GREY);
        lv_obj_set_style_text_align(m, LV_TEXT_ALIGN_LEFT, 0);
        lv_label_set_text(m, b);
        lv_obj_set_pos(m, 12, 54);

        lv_obj_t *d = mk_box(row);
        lv_obj_set_size(d, FL_DEL_W, FL_ROW_H);
        lv_obj_set_style_bg_color(d, lv_color_hex(0xFF3B30), 0);
        lv_obj_set_style_bg_opa(d, LV_OPA_COVER, 0);
        lv_obj_add_flag(d, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SNAPPABLE);
        lv_obj_add_event_cb(d, fl_del_cb, LV_EVENT_SHORT_CLICKED, NULL);
        lv_obj_t *dl = mk_label(d, &font_cube_28, lv_color_white());
        lv_label_set_text(dl, "Delete");
        lv_obj_center(dl);
    }
}

static void fl_tick(lv_timer_t *t)
{
    int d = s_fl_done;
    if (d) {
        s_fl_done = 0;
        if (d == 1) fl_fill();
        else fv_ready(d == 2);
    }
    if (s_fp) fp_refresh();
}

static void fl_open(void)
{
    if (s_fl) return;
    lv_display_trigger_activity(NULL);                // открыли кнопкой: отсчёт «15 с без касаний» — заново
    ui_newfiles_clear();
    s_fl = lv_obj_create(s_scr);
    lv_obj_remove_style_all(s_fl);
    lv_obj_set_size(s_fl, 480, 480);
    lv_obj_set_style_bg_color(s_fl, C_BG, 0);
    lv_obj_set_style_bg_opa(s_fl, LV_OPA_COVER, 0);
    lv_obj_remove_flag(s_fl, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_fl, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_fl, press_cb, LV_EVENT_PRESSED, NULL);

    lv_obj_t *h = mk_label(s_fl, &font_cube_28, C_TEXT);
    lv_label_set_text(h, "Files");
    lv_obj_set_pos(h, 32, 38);
    fl_pill(s_fl, "Close", fl_close_cb);

    s_fl_box = mk_box(s_fl);
    lv_obj_set_size(s_fl_box, 440, 480 - 100);
    lv_obj_set_pos(s_fl_box, 20, 100);
    lv_obj_add_flag(s_fl_box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(s_fl_box, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(s_fl_box, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_flex_flow(s_fl_box, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_bottom(s_fl_box, 24, 0);

    s_fl_msg = mk_label(s_fl, &font_cube_28, C_GREY);
    lv_label_set_text(s_fl_msg, "Loading...");
    lv_obj_center(s_fl_msg);

    fl_orphan_free();
    s_fl_tmr = lv_timer_create(fl_tick, 200, NULL);
    if (!fl_start(1)) lv_label_set_text(s_fl_msg, "Busy, try again");
}

// ---- для кнопок и часов
static bool fl_idle_close(uint32_t idle_ms)
{
    if (!s_fl) return false;
    if (s_fp) {
        if (media_playing() && !media_paused()) return false;
        if (idle_ms > FL_VIEW_IDLE) { fl_close(); return true; }
        return false;
    }
    if (s_fv) { if (idle_ms > FL_VIEW_IDLE) { fl_close(); return true; } return false; }
    if (idle_ms > FL_IDLE_MS) { fl_close(); return true; }
    return false;
}

static void newf_tap_cb(lv_event_t *e)
{
    if (s_gesture) { s_gesture = false; return; }
    if (!ui_is_awake()) { ui_wake(); return; }
    fl_open();
}

bool ui_files_player(void) { return s_fl && s_fp; }

void ui_files_vol(int d)
{
    media_set_volume(media_volume() + d);
    if (s_fp) fp_refresh();
}

void ui_files_pause(void)
{
    if (!s_fp) return;
    if (media_playing()) media_pause(!media_paused());
    fp_refresh();
}

// BOOT: на часах — открыть список, в списке — закрыть (картинку — закрыть). true — нажатие обработано.
bool ui_files_boot(void)
{
    if (s_fl) {
        if (s_fv) fv_close();
        else fl_close();
        return true;
    }
    if (!ui_is_awake() || s_shade || s_cal || s_nl || s_pl || s_qr_open || s_nt || s_fr || s_ring) return false;
    fl_open();
    return true;
}
