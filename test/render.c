/**
 * Host check of the parts that need the Flipper to run: draws the app's screens
 * into PNG files with the firmware's fonts, and runs the font file, timetable and
 * log code against the real files. See the Makefile for the stand-ins it is built with.
 *
 *     make -C test render
 */
#include <furi.h>
#include <gui/canvas.h>
#include <zlib.h>

#include "../lbj_font.h"
#include "../lbj_log.h"
#include "../lbj_names.h"
#include "../lbj_store.h"
#include "../lbj_timetable.h"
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
    LbjTimetable* timetable,
    uint32_t now) {
    memset(model, 0, sizeof(*model));
    model->train = store->trains[index];
    model->position = index + 1;
    model->total = store->count;
    model->now = now;
    if(model->train.flags & LbjHasRoute) {
        model->route_cells = lbj_font_render_route(font, model->train.route, model->route_glyphs);
    }
    LbjTrainEnds ends;
    if(timetable &&
       lbj_timetable_find(timetable, model->train.train_class, model->train.number, &ends)) {
        model->origin_cells = lbj_font_render_station(font, ends.origin, model->origin_glyphs);
        model->destination_cells =
            lbj_font_render_station(font, ends.destination, model->destination_glyphs);
    }
}

/* What the app does with the setting on English */
static void fill_english(LbjDetailModel* model, LbjNames* names, LbjTimetable* timetable) {
    LbjTrainEnds ends;
    if((model->train.flags & LbjHasRoute) &&
       lbj_names_get(names, model->train.route, LBJ_ROUTE_BYTES, model->route_text)) {
        model->route_cells = 0;
    }
    if(lbj_timetable_find(timetable, model->train.train_class, model->train.number, &ends)) {
        CHECK(lbj_names_get(names, ends.origin, LBJ_STATION_BYTES, model->origin_text));
        CHECK(lbj_names_get(names, ends.destination, LBJ_STATION_BYTES, model->destination_text));
        model->origin_cells = 0;
        model->destination_cells = 0;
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

#define TABLE_SYNCED  APP_DATA_PATH("timetable.bin")
#define TABLE_SYNCED2 APP_DATA_PATH("timetable 2.bin")

/* Two stations and three trains, two of them with neighbouring numbers */
static void write_table(const char* path, uint32_t date, size_t cut) {
    uint8_t table[16 + 2 * 10 + 3 * 8] = {'L', 'B', 'J', 'T', 1, 10, 8, 0};
    memcpy(table + 8, &date, 4);
    table[12] = 2;
    table[14] = 3;
    memcpy(table + 16, "\xB1\xB1\xBE\xA9", 4); /* Beijing */
    memcpy(table + 26, "\xCE\xDA\xC2\xB3\xC4\xBE\xC6\xEB\xC4\xCF", 10); /* longest */
    const uint8_t trains[3][8] = {
        {'G', 0, 1, 0, 0, 0, 1, 0}, {'G', 0, 2, 0, 1, 0, 0, 0}, {'K', 0, 0xB6, 5, 1, 0, 1, 0}};
    memcpy(table + 36, trains, sizeof(trains));
    FILE* file = fopen(path, "wb");
    CHECK(file != NULL);
    if(!file) return;
    fwrite(table, 1, sizeof(table) - cut, file);
    fclose(file);
}

static void check_timetable(void) {
    LbjTrainEnds ends;
    remove(TABLE_SYNCED);
    remove(TABLE_SYNCED2);

    LbjTimetable* timetable = lbj_timetable_alloc(NULL);
    const LbjTimetableInfo* info = lbj_timetable_get_info(timetable);
    const uint32_t bundled = info->date;
    CHECK(bundled >= 20261228);
    CHECK(info->trains > 10000);
    CHECK(!info->synced);
    /* G1 leaves Beijing, from whichever of its stations */
    CHECK(lbj_timetable_find(timetable, "G", "1", &ends));
    CHECK(memcmp(ends.origin, "\xB1\xB1\xBE\xA9", 4) == 0);

    /* Refused: older, cut short, not a table, wrong name */
    write_table(TABLE_SYNCED, 20250101, 0);
    write_table(TABLE_SYNCED2, 20990101, 1);
    write_table(APP_DATA_PATH("timetable.new"), 20990101, 0);
    lbj_timetable_rescan(timetable);
    CHECK(info->date == bundled && !info->synced);

    /* Two newer ones: the newest counts */
    write_table(TABLE_SYNCED, 20980101, 0);
    write_table(TABLE_SYNCED2, 20990101, 0);
    lbj_timetable_rescan(timetable);
    CHECK(info->date == 20990101 && info->synced && info->trains == 3);
    CHECK(lbj_timetable_find(timetable, "G", "1", &ends));
    CHECK(memcmp(ends.origin, "\xB1\xB1\xBE\xA9\0\0\0\0\0", 10) == 0);
    CHECK(memcmp(ends.destination, "\xCE\xDA\xC2\xB3\xC4\xBE\xC6\xEB\xC4\xCF", 10) == 0);
    CHECK(lbj_timetable_find(timetable, "G", "2", &ends));
    CHECK(ends.origin[0] == 0xCE && ends.destination[0] == 0xB1);
    CHECK(lbj_timetable_find(timetable, "K", "1462", &ends));
    CHECK(lbj_timetable_find(timetable, "G", "0002", &ends));
    CHECK(!lbj_timetable_find(timetable, "G", "3", &ends));
    CHECK(!lbj_timetable_find(timetable, "K", "1", &ends));
    CHECK(!lbj_timetable_find(timetable, "Z", "1", &ends));
    CHECK(!lbj_timetable_find(timetable, "", "1", &ends));
    CHECK(!lbj_timetable_find(timetable, "DJ", "1", &ends));
    CHECK(!lbj_timetable_find(timetable, "G", "", &ends));
    CHECK(!lbj_timetable_find(timetable, "G", "65537", &ends));
    CHECK(!lbj_timetable_find(timetable, "G", "1?", &ends));

    /* Replaced by half a file while it is in use */
    write_table(TABLE_SYNCED2, 20990101, 5);
    CHECK(!lbj_timetable_find(timetable, "G", "1", &ends));
    lbj_timetable_rescan(timetable);
    CHECK(info->date == 20980101);
    remove(TABLE_SYNCED2);
    remove(APP_DATA_PATH("timetable.new"));
    lbj_timetable_free(timetable);
}

static void check_name(LbjNames* names, const char* chinese, const char* expected) {
    char english[LBJ_ENGLISH_SIZE];
    bool found = lbj_names_get(names, (const uint8_t*)chinese, (uint8_t)strlen(chinese), english);
    if(strcmp(english, expected) != 0 || found != (expected[0] != '\0')) {
        printf("FAILED name: \"%s\" instead of \"%s\"\n", english, expected);
        failures++;
    }
}

static void check_names(void) {
    LbjNames* names = lbj_names_alloc(NULL);
    /* From the list */
    check_name(names, "\xB1\xB1\xBE\xA9\xCE\xF7", "Beijing West");
    check_name(names, "\xB9\xFE\xB6\xFB\xB1\xF5", "Harbin");
    check_name(names, "\xCF\xE3\xB8\xDB\xCE\xF7\xBE\xC5\xC1\xFA", "Hong Kong West Kowloon");
    /* Routes heard in the field, padded on either side */
    check_name(names, "\xBE\xA9\xB3\xD0\xCF\xDF  ", "Jingcheng Line");
    check_name(names, "  \xB3\xC9\xC0\xA5\xCF\xDF", "Chengkun Line");
    check_name(names, "\xD6\xD8\xC7\xEC\xCA\xE0\xC5\xA6", "Chongqing Hub");
    check_name(names, "\xCE\xF7\xB3\xC9\xBF\xCD\xD7\xA8", "Xicheng HSR");
    check_name(names, "\xB3\xC9\xB6\xBC\xBB\xB7\xCF\xDF", "Chengdu Loop Line");
    /* Spelled: the apostrophe, a direction and a name that only looks like one */
    check_name(names, "\xCE\xF7\xB0\xB2\xCA\xE0\xC5\xA6", "Xi'an Hub");
    check_name(names, "\xB3\xA4\xB0\xB2\xB1\xB1", "Chang'an North");
    check_name(names, "\xB3\xA4\xB1\xB1", "Changbei");
    check_name(names, "\xCF\xDF", "Xian");
    check_name(
        names,
        "\xC9\xF2\xB4\xF3"
        "2\xCF\xDF",
        "Shenda2 Line");
    /* Damaged: no such character, half a one */
    check_name(names, "\x8E\xF7\xBF\xB5\xCF\xDF  ", "?Kang Line");
    check_name(names, "\xBE\xA9\xBE", "Jing?");
    check_name(names, "        ", "");
    check_name(names, "", "");
    /* The longest there can be */
    check_name(
        names, "\xCB\xAB\xCB\xAB\xCB\xAB\xCB\xAB\xCB\xAB", "Shuangshuangshuangshuangshuang");

    /* Every station of the timetable, with its characters all known */
    FILE* file = fopen("../files/timetable.bin", "rb");
    CHECK(file != NULL);
    if(file) {
        uint8_t header[16];
        CHECK(fread(header, 1, sizeof(header), file) == sizeof(header));
        for(int i = header[12] | (header[13] << 8); i > 0; i--) {
            uint8_t station[LBJ_STATION_BYTES];
            char english[LBJ_ENGLISH_SIZE];
            CHECK(fread(station, 1, sizeof(station), file) == sizeof(station));
            CHECK(lbj_names_get(names, station, sizeof(station), english));
            CHECK(!strchr(english, '?'));
        }
        fclose(file);
    }
    lbj_names_free(names);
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
    /* Leaves a table with K1462 and the longest station name behind */
    check_timetable();
    check_names();
    LbjTimetable* timetable = lbj_timetable_alloc(NULL);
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
    fill_detail(&detail_model, &store, 0, font, NULL, now);
    CHECK(detail_model.route_cells == 3);
    lbj_draw_detail(canvas, &detail_model);
    save_png(canvas, folder, "6_detail");

    /* The same with origin and destination */
    shim_canvas_clear(canvas);
    fill_detail(&detail_model, &store, 0, font, timetable, now);
    CHECK(detail_model.origin_cells == 5 && detail_model.destination_cells == 5);
    lbj_draw_detail(canvas, &detail_model);
    save_png(canvas, folder, "10_detail_ends_wide");
    shim_canvas_clear(canvas);
    remove(TABLE_SYNCED);
    lbj_timetable_rescan(timetable);
    snprintf(detail_model.train.train_class, 3, "G");
    snprintf(detail_model.train.number, 7, "1");
    store.trains[0] = detail_model.train;
    fill_detail(&detail_model, &store, 0, font, timetable, now);
    lbj_draw_detail(canvas, &detail_model);
    save_png(canvas, folder, "11_detail_ends");

    /* Names in English: on one line, on two, and next to a long train name */
    LbjNames* names = lbj_names_alloc(NULL);
    shim_canvas_clear(canvas);
    fill_english(&detail_model, names, timetable);
    snprintf(detail_model.destination_text, LBJ_ENGLISH_SIZE, "Shanghai");
    lbj_draw_detail(canvas, &detail_model);
    save_png(canvas, folder, "13_detail_english");
    shim_canvas_clear(canvas);
    snprintf(detail_model.origin_text, LBJ_ENGLISH_SIZE, "Hong Kong West Kowloon");
    snprintf(detail_model.destination_text, LBJ_ENGLISH_SIZE, "Shanghai Hongqiao");
    snprintf(detail_model.route_text, LBJ_ENGLISH_SIZE, "Chengdu Loop Line");
    snprintf(detail_model.train.number, 7, "41021");
    detail_model.train.number_unsure = true;
    lbj_draw_detail(canvas, &detail_model);
    save_png(canvas, folder, "14_detail_english_two_lines");
    lbj_names_free(names);

    /* Timetable screen */
    shim_canvas_clear(canvas);
    lbj_draw_sync(canvas, lbj_timetable_get_info(timetable));
    save_png(canvas, folder, "12_sync");
    lbj_timetable_free(timetable);

    /* Detail: info message only */
    shim_canvas_clear(canvas);
    fill_detail(&detail_model, &store, 1, font, NULL, now);
    CHECK(detail_model.route_cells == 0);
    lbj_draw_detail(canvas, &detail_model);
    save_png(canvas, folder, "7_detail_info_only");

    /* Detail: the widest of everything, route with a full width digit */
    shim_canvas_clear(canvas);
    fill_detail(&detail_model, &store, 3, font, NULL, now);
    CHECK(detail_model.route_cells == 4);
    detail_model.train.count = 1234;
    detail_model.train.rssi = -120;
    lbj_draw_detail(canvas, &detail_model);
    save_png(canvas, folder, "8_detail_wide");

    /* Detail: locomotive without a train number */
    shim_canvas_clear(canvas);
    fill_detail(&detail_model, &store, 4, font, NULL, now);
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
