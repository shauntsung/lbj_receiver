/**
 * Host check of the parts that need the Flipper to run: draws the app's screens
 * into PNG files with the firmware's fonts, and runs the font file and log code
 * against the real font file. See the Makefile for the stand-ins it is built with.
 *
 *     make -C test render
 */
#include <furi.h>
#include <gui/canvas.h>
#include <zlib.h>

#include "../lbj_font.h"
#include "../lbj_log.h"
#include "../lbj_store.h"
#include "../views/lbj_draw.h"

#define SCALE  4
#define WIDTH  128
#define HEIGHT 64

static int failures;

#define CHECK(condition)                                                  \
    do {                                                                  \
        if(!(condition)) {                                                \
            printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #condition); \
            failures++;                                                   \
        }                                                                 \
    } while(0)

static void put_be32(uint8_t* out, uint32_t value) {
    out[0] = (uint8_t)(value >> 24);
    out[1] = (uint8_t)(value >> 16);
    out[2] = (uint8_t)(value >> 8);
    out[3] = (uint8_t)value;
}

static void png_chunk(FILE* file, const char* type, const uint8_t* data, uint32_t size) {
    uint8_t head[8];
    uint8_t tail[4];
    put_be32(head, size);
    memcpy(head + 4, type, 4);
    uint32_t crc = (uint32_t)crc32(0, head + 4, 4);
    if(size) crc = (uint32_t)crc32(crc, data, size);
    put_be32(tail, crc);

    fwrite(head, 1, sizeof(head), file);
    if(size) fwrite(data, 1, size, file);
    fwrite(tail, 1, sizeof(tail), file);
}

/* The screen in the colours of the Flipper's display, SCALE times enlarged */
static void save_png(Canvas* canvas, const char* folder, const char* name) {
    static const uint8_t on[3] = {0x10, 0x08, 0x00};
    static const uint8_t off[3] = {0xFF, 0x8C, 0x29};
    const uint32_t width = WIDTH * SCALE;
    const uint32_t height = HEIGHT * SCALE;
    const size_t row_size = 1 + (size_t)width * 3;

    uint8_t* raw = malloc(row_size * height);
    for(uint32_t y = 0; y < height; y++) {
        uint8_t* row = raw + row_size * y;
        *row++ = 0;
        for(uint32_t x = 0; x < width; x++) {
            bool pixel = shim_canvas_pixel(canvas, (int)(x / SCALE), (int)(y / SCALE));
            memcpy(row, pixel ? on : off, 3);
            row += 3;
        }
    }
    uLongf packed_size = compressBound((uLong)(row_size * height));
    uint8_t* packed = malloc(packed_size);
    compress(packed, &packed_size, raw, (uLong)(row_size * height));

    char path[256];
    snprintf(path, sizeof(path), "%s/%s.png", folder, name);
    FILE* file = fopen(path, "wb");
    if(!file) {
        printf("FAILED: cannot write %s\n", path);
        failures++;
    } else {
        /* 8 bit RGB */
        uint8_t header[13] = {0};
        put_be32(header, width);
        put_be32(header + 4, height);
        header[8] = 8;
        header[9] = 2;
        fwrite("\x89PNG\r\n\x1a\n", 1, 8, file);
        png_chunk(file, "IHDR", header, sizeof(header));
        png_chunk(file, "IDAT", packed, (uint32_t)packed_size);
        png_chunk(file, "IEND", NULL, 0);
        fclose(file);
        printf("wrote %s\n", path);
    }
    free(packed);
    free(raw);
}

static LbjFrame frame_info(const char* train, uint8_t function, uint16_t speed, uint32_t km_x10) {
    LbjFrame frame;
    memset(&frame, 0, sizeof(frame));
    frame.flags = LbjHasDirection | LbjHasTrain | LbjHasSpeed | LbjHasKm;
    frame.function = function;
    snprintf(frame.train, sizeof(frame.train), "%s", train);
    frame.speed = speed;
    frame.km_x10 = km_x10;
    snprintf(
        frame.raw_info,
        sizeof(frame.raw_info),
        "%5s %3u %5lu",
        train,
        speed,
        (unsigned long)km_x10);
    return frame;
}

static void frame_add_info2(
    LbjFrame* frame,
    const char* train_class,
    const char* loco,
    const char* route,
    const char* longitude,
    const char* latitude) {
    frame->flags |= LbjHasInfo2;
    if(train_class) {
        frame->flags |= LbjHasClass;
        snprintf(frame->train_class, sizeof(frame->train_class), "%s", train_class);
    }
    if(loco) {
        frame->flags |= LbjHasLoco;
        snprintf(frame->loco, sizeof(frame->loco), "%s", loco);
        frame->loco_end = 1;
    }
    if(route) {
        frame->flags |= LbjHasRoute;
        memset(frame->route, ' ', sizeof(frame->route));
        memcpy(frame->route, route, strlen(route));
    }
    if(longitude) {
        frame->flags |= LbjHasPosition;
        snprintf(frame->longitude, sizeof(frame->longitude), "%s", longitude);
        snprintf(frame->latitude, sizeof(frame->latitude), "%s", latitude);
    }
}

static void fill_main(LbjMainModel* model, const LbjStore* store, uint32_t now) {
    memset(model, 0, sizeof(*model));
    memcpy(model->trains, store->trains, sizeof(model->trains));
    model->count = store->count;
    model->status = (LbjStatus){
        .now = now,
        .rssi = -93,
        .sync_count = 41,
        .codewords = 612,
        .have_time = store->have_time,
        .hour = store->hour,
        .minute = store->minute,
    };
}

static void fill_detail(
    LbjDetailModel* model,
    const LbjStore* store,
    uint8_t index,
    LbjFont* font,
    uint32_t now) {
    memset(model, 0, sizeof(*model));
    model->train = store->trains[index];
    model->position = index + 1;
    model->total = store->count;
    model->now = now;
    if(model->train.flags & LbjHasRoute) {
        model->route_cells = lbj_font_render_route(font, model->train.route, model->route_glyphs);
    }
}

/* Route names in GB2312: Jing-Hu line, Longhai line, and one with a digit in it */
#define ROUTE_JINGHU  "\xBE\xA9\xBB\xA6\xCF\xDF"
#define ROUTE_LONGHAI "\xC2\xA4\xBA\xA3\xCF\xDF"
#define ROUTE_MIXED            \
    "\xC9\xF2\xB4\xF3\xCF\xDF" \
    "2"

/* The shim's clock stands still on this day */
#define LOG_FILE   APP_DATA_PATH("lbj_2026-12-08.csv")
#define OLD_HEADER "date,time,direction,train\n"

static size_t count_text(const char* text, const char* needle) {
    size_t count = 0;
    for(const char* p = strstr(text, needle); p; p = strstr(p + 1, needle))
        count++;
    return count;
}

/* The header of this version once, below the one an older version left behind,
 * and the repaired bits of a train number in the last column */
static void check_log_file(void) {
    static char text[8192];
    FILE* file = fopen(LOG_FILE, "rb");
    CHECK(file != NULL);
    if(!file) return;
    size_t size = fread(text, 1, sizeof(text) - 1, file);
    fclose(file);
    text[size] = '\0';

    CHECK(strncmp(text, OLD_HEADER, strlen(OLD_HEADER)) == 0);
    CHECK(strncmp(text + strlen(OLD_HEADER), "date,time,direction,train,class,", 32) == 0);
    CHECK(count_text(text, "raw_info,raw_info2,train_fixed_bits\n") == 1);
    CHECK(count_text(text, "\"86744   0   117\",\"\",0\n") == 1);
    CHECK(count_text(text, "\"41021  64  2401\",\"\",2\n") == 1);
    CHECK(count_text(text, "14:03,\"\",\"\",\n") == 1); /* no train, no count */
}

int main(int argc, char** argv) {
    const char* folder = (argc > 1) ? argv[1] : ".";
    Canvas* canvas = shim_canvas_alloc();
    LbjFont* font = lbj_font_alloc(NULL);
    LbjLog* log = lbj_log_alloc(NULL, font);
    LbjStore store;
    LbjMainModel main_model;
    LbjDetailModel detail_model;
    LbjFrame frame;
    uint32_t now = 100000;

    CHECK(lbj_font_is_loaded(font));
    lbj_store_init(&store);

    /* A log begun by an older version of the app */
    FILE* old_log = fopen(LOG_FILE, "wb");
    CHECK(old_log != NULL);
    if(old_log) {
        fputs(OLD_HEADER, old_log);
        fclose(old_log);
    }

    /* Nothing heard yet */
    fill_main(&main_model, &store, now);
    lbj_draw_main(canvas, &main_model);
    save_png(canvas, folder, "1_listening");

    /* The radio cannot tune to the channel */
    shim_canvas_clear(canvas);
    main_model.status.error = "821 MHz not allowed";
    lbj_draw_main(canvas, &main_model);
    save_png(canvas, folder, "2_error");

    /* A time broadcast, then trains */
    memset(&frame, 0, sizeof(frame));
    frame.flags = LbjHasTime;
    frame.hour = 14;
    frame.minute = 3;
    CHECK(lbj_store_add(&store, &frame, now, -90, NULL) == LbjStoreTime);
    CHECK(lbj_log_write(log, &frame, -90));
    shim_canvas_clear(canvas);
    fill_main(&main_model, &store, now);
    lbj_draw_main(canvas, &main_model);
    save_png(canvas, folder, "3_listening_time");

    frame = frame_info("86744", LBJ_FUNC_DOWN, 0, 117);
    CHECK(lbj_store_add(&store, &frame, now, -101, NULL) == LbjStoreNew);
    CHECK(lbj_log_write(log, &frame, -101));

    /* A locomotive on its own: no train number, shown by its road number */
    now += 200000;
    memset(&frame, 0, sizeof(frame));
    frame_add_info2(&frame, NULL, "23700125", NULL, NULL, NULL);
    CHECK(lbj_store_add(&store, &frame, now, -97, NULL) == LbjStoreNew);
    CHECK(lbj_log_write(log, &frame, -97));

    now += 100000;
    frame = frame_info("55001", LBJ_FUNC_UP, 350, 12345);
    frame_add_info2(&frame, "DJ", "30500012", ROUTE_MIXED, "121370000", "38550000");
    CHECK(lbj_store_add(&store, &frame, now, -88, NULL) == LbjStoreNew);
    CHECK(lbj_log_write(log, &frame, -88));

    now += 60000;
    frame = frame_info("2587", 0, 72, 9004);
    frame_add_info2(&frame, "T", "14101234", ROUTE_LONGHAI, "113390000", "34450000");
    CHECK(lbj_store_add(&store, &frame, now, -79, NULL) == LbjStoreNew);

    now += 30000;
    frame = frame_info("41021", LBJ_FUNC_DOWN, 64, 2401);
    frame.train_fixed = LBJ_TRAIN_UNSURE_BITS; /* shown as "41021?" */
    snprintf(frame.raw_info, sizeof(frame.raw_info), "41021  64  2401");
    CHECK(lbj_store_add(&store, &frame, now, -84, NULL) == LbjStoreNew);
    CHECK(lbj_log_write(log, &frame, -84));

    now += 20000;
    frame = frame_info("1462", LBJ_FUNC_UP, 118, 2356);
    frame_add_info2(&frame, "K", "23900931", ROUTE_JINGHU, "117190401", "39058290");
    CHECK(lbj_store_add(&store, &frame, now, -67, NULL) == LbjStoreNew);
    CHECK(lbj_log_write(log, &frame, -67));
    now += 4000;
    frame.speed = 116;
    frame.km_x10 = 2355;
    CHECK(lbj_store_add(&store, &frame, now, -65, NULL) == LbjStoreUpdated);
    now += 8000;
    CHECK(store.count == 6);

    shim_canvas_clear(canvas);
    fill_main(&main_model, &store, now);
    lbj_draw_main(canvas, &main_model);
    save_png(canvas, folder, "4_list");

    shim_canvas_clear(canvas);
    main_model.selected = 3;
    main_model.top = 2;
    lbj_draw_main(canvas, &main_model);
    save_png(canvas, folder, "5_list_scrolled");

    /* Detail: everything known */
    shim_canvas_clear(canvas);
    fill_detail(&detail_model, &store, 0, font, now);
    CHECK(detail_model.route_cells == 3);
    lbj_draw_detail(canvas, &detail_model);
    save_png(canvas, folder, "6_detail");

    /* Detail: info message only */
    shim_canvas_clear(canvas);
    fill_detail(&detail_model, &store, 1, font, now);
    CHECK(detail_model.route_cells == 0);
    lbj_draw_detail(canvas, &detail_model);
    save_png(canvas, folder, "7_detail_info_only");

    /* Detail: the widest of everything, route with a full width digit */
    shim_canvas_clear(canvas);
    fill_detail(&detail_model, &store, 3, font, now);
    CHECK(detail_model.route_cells == 4);
    detail_model.train.count = 1234;
    detail_model.train.rssi = -120;
    lbj_draw_detail(canvas, &detail_model);
    save_png(canvas, folder, "8_detail_wide");

    /* Detail: locomotive without a train number */
    shim_canvas_clear(canvas);
    fill_detail(&detail_model, &store, 4, font, now);
    lbj_draw_detail(canvas, &detail_model);
    save_png(canvas, folder, "9_detail_loco_only");

    /* Route names as text */
    FuriString* text = furi_string_alloc();
    lbj_font_route_utf8(font, store.trains[0].route, text);
    CHECK(strcmp(furi_string_get_cstr(text), "\xE4\xBA\xAC\xE6\xB2\xAA\xE7\xBA\xBF") == 0);
    lbj_font_route_utf8(font, store.trains[3].route, text);
    CHECK(
        strcmp(
            furi_string_get_cstr(text),
            "\xE6\xB2\x88\xE5\xA4\xA7\xE7\xBA\xBF"
            "2") == 0);
    /* A code that is not in GB2312, and half a character at the end */
    const uint8_t broken[LBJ_ROUTE_BYTES] = {0xBE, 0xA9, 0xAA, 0xA1, 'A', ' ', ' ', 0xBE};
    lbj_font_route_utf8(font, broken, text);
    CHECK(strcmp(furi_string_get_cstr(text), "\xE4\xBA\xAC?A  ?") == 0);
    uint8_t glyphs[LBJ_ROUTE_CELLS][LBJ_GLYPH_BYTES];
    CHECK(lbj_font_render_route(font, broken, glyphs) == 6);
    const uint8_t blank[LBJ_ROUTE_BYTES] = {' ', ' ', ' ', ' ', ' ', ' ', ' ', ' '};
    CHECK(lbj_font_render_route(font, blank, glyphs) == 0);
    furi_string_free(text);

    check_log_file();

    lbj_log_free(log);
    lbj_font_free(font);

    printf("%d failed\n", failures);
    return failures ? 1 : 0;
}
