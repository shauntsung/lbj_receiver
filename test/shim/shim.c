/* Host stand-ins, see the headers next to this file */
#include <furi.h>
#include <furi_hal.h>
#include <gui/canvas.h>
#include <storage/storage.h>

#include <dirent.h>
#include <u8g2.h>

void shim_log(const char* tag, const char* format, ...) {
    va_list args;
    va_start(args, format);
    fprintf(stderr, "[%s] ", tag);
    vfprintf(stderr, format, args);
    fprintf(stderr, "\n");
    va_end(args);
}

/* Strings */

struct FuriString {
    char* data;
    size_t size;
    size_t capacity;
};

static void string_reserve(FuriString* string, size_t size) {
    if(size + 1 <= string->capacity) return;
    string->capacity = (size + 1) * 2;
    string->data = realloc(string->data, string->capacity);
}

static void string_append(FuriString* string, const char* text, size_t length) {
    string_reserve(string, string->size + length);
    memcpy(string->data + string->size, text, length);
    string->size += length;
    string->data[string->size] = '\0';
}

FuriString* furi_string_alloc(void) {
    FuriString* string = calloc(1, sizeof(FuriString));
    string_reserve(string, 15);
    string->data[0] = '\0';
    return string;
}

void furi_string_free(FuriString* string) {
    free(string->data);
    free(string);
}

void furi_string_reset(FuriString* string) {
    string->size = 0;
    string->data[0] = '\0';
}

void furi_string_push_back(FuriString* string, char c) {
    string_append(string, &c, 1);
}

void furi_string_utf8_push(FuriString* string, uint32_t unicode) {
    char utf8[4];
    size_t length;
    if(unicode < 0x80) {
        utf8[0] = (char)unicode;
        length = 1;
    } else if(unicode < 0x800) {
        utf8[0] = (char)(0xC0 | (unicode >> 6));
        utf8[1] = (char)(0x80 | (unicode & 0x3F));
        length = 2;
    } else if(unicode < 0x10000) {
        utf8[0] = (char)(0xE0 | (unicode >> 12));
        utf8[1] = (char)(0x80 | ((unicode >> 6) & 0x3F));
        utf8[2] = (char)(0x80 | (unicode & 0x3F));
        length = 3;
    } else {
        utf8[0] = (char)(0xF0 | (unicode >> 18));
        utf8[1] = (char)(0x80 | ((unicode >> 12) & 0x3F));
        utf8[2] = (char)(0x80 | ((unicode >> 6) & 0x3F));
        utf8[3] = (char)(0x80 | (unicode & 0x3F));
        length = 4;
    }
    string_append(string, utf8, length);
}

void furi_string_cat(FuriString* string, const char* text) {
    string_append(string, text, strlen(text));
}

static int string_vcat(FuriString* string, const char* format, va_list args) {
    va_list copy;
    va_copy(copy, args);
    int length = vsnprintf(NULL, 0, format, copy);
    va_end(copy);
    string_reserve(string, string->size + (size_t)length);
    vsnprintf(string->data + string->size, (size_t)length + 1, format, args);
    string->size += (size_t)length;
    return length;
}

int furi_string_printf(FuriString* string, const char* format, ...) {
    va_list args;
    va_start(args, format);
    furi_string_reset(string);
    int length = string_vcat(string, format, args);
    va_end(args);
    return length;
}

int furi_string_cat_printf(FuriString* string, const char* format, ...) {
    va_list args;
    va_start(args, format);
    int length = string_vcat(string, format, args);
    va_end(args);
    return length;
}

void furi_string_replace_all(FuriString* string, const char* needle, const char* replace) {
    FuriString* result = furi_string_alloc();
    size_t needle_length = strlen(needle);
    const char* from = string->data;
    const char* hit;
    while((hit = strstr(from, needle))) {
        string_append(result, from, (size_t)(hit - from));
        furi_string_cat(result, replace);
        from = hit + needle_length;
    }
    furi_string_cat(result, from);

    furi_string_reset(string);
    string_append(string, result->data, result->size);
    furi_string_free(result);
}

const char* furi_string_get_cstr(const FuriString* string) {
    return string->data;
}

size_t furi_string_size(const FuriString* string) {
    return string->size;
}

/* Clock */

void furi_hal_rtc_get_datetime(DateTime* datetime) {
    *datetime = (DateTime){
        .year = 2026, .month = 12, .day = 8, .hour = 14, .minute = 3, .second = 27, .weekday = 2};
}

/* Files */

struct File {
    FILE* handle;
    DIR* dir;
};

File* storage_file_alloc(Storage* storage) {
    UNUSED(storage);
    return calloc(1, sizeof(File));
}

void storage_file_free(File* file) {
    if(file->handle) fclose(file->handle);
    free(file);
}

bool storage_file_open(File* file, const char* path, FS_AccessMode access, FS_OpenMode mode) {
    furi_check(!file->handle);
    const char* stdio_mode = "rb";
    if(access & FSAM_WRITE) {
        stdio_mode = (mode == FSOM_OPEN_APPEND) ? "ab" : "wb";
    }
    file->handle = fopen(path, stdio_mode);
    return file->handle != NULL;
}

bool storage_file_close(File* file) {
    if(!file->handle) return false;
    fclose(file->handle);
    file->handle = NULL;
    return true;
}

size_t storage_file_read(File* file, void* buffer, size_t size) {
    return file->handle ? fread(buffer, 1, size, file->handle) : 0;
}

size_t storage_file_write(File* file, const void* buffer, size_t size) {
    return file->handle ? fwrite(buffer, 1, size, file->handle) : 0;
}

bool storage_file_seek(File* file, uint32_t offset, bool from_start) {
    if(!file->handle) return false;
    return fseek(file->handle, (long)offset, from_start ? SEEK_SET : SEEK_CUR) == 0;
}

uint64_t storage_file_size(File* file) {
    if(!file->handle) return 0;
    long position = ftell(file->handle);
    fseek(file->handle, 0, SEEK_END);
    long size = ftell(file->handle);
    fseek(file->handle, position, SEEK_SET);
    return (uint64_t)size;
}

bool file_info_is_dir(const FileInfo* info) {
    return info->flags & 1;
}

bool storage_dir_open(File* file, const char* path) {
    furi_check(!file->dir);
    file->dir = opendir(path);
    return file->dir != NULL;
}

bool storage_dir_close(File* file) {
    if(!file->dir) return false;
    closedir(file->dir);
    file->dir = NULL;
    return true;
}

bool storage_dir_read(File* file, FileInfo* info, char* name, uint16_t name_length) {
    struct dirent* entry;
    do {
        entry = file->dir ? readdir(file->dir) : NULL;
        if(!entry) return false;
    } while(strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0);
    info->flags = (entry->d_type == DT_DIR) ? 1 : 0;
    info->size = 0;
    snprintf(name, name_length, "%s", entry->d_name);
    return true;
}

/* Canvas: what the firmware's canvas.c does with the same calls */

#define SCREEN_WIDTH  128
#define SCREEN_HEIGHT 64

struct Canvas {
    u8g2_t fb;
    uint8_t buffer[SCREEN_WIDTH * SCREEN_HEIGHT / 8];
};

static uint8_t shim_u8x8_callback(u8x8_t* u8x8, uint8_t msg, uint8_t arg_int, void* arg_ptr) {
    UNUSED(u8x8);
    UNUSED(msg);
    UNUSED(arg_int);
    UNUSED(arg_ptr);
    return 1;
}

Canvas* shim_canvas_alloc(void) {
    Canvas* canvas = calloc(1, sizeof(Canvas));
    u8g2_SetupDisplay(
        &canvas->fb,
        u8x8_d_ssd1306_128x64_noname,
        u8x8_cad_001,
        shim_u8x8_callback,
        shim_u8x8_callback);
    u8g2_SetupBuffer(
        &canvas->fb, canvas->buffer, SCREEN_HEIGHT / 8, u8g2_ll_hvline_vertical_top_lsb, U8G2_R0);
    shim_canvas_clear(canvas);
    return canvas;
}

void shim_canvas_clear(Canvas* canvas) {
    u8g2_ClearBuffer(&canvas->fb);
    canvas_set_color(canvas, ColorBlack);
    canvas_set_font(canvas, FontSecondary);
    canvas_set_bitmap_mode(canvas, false);
}

bool shim_canvas_pixel(Canvas* canvas, int x, int y) {
    return (canvas->buffer[(y / 8) * SCREEN_WIDTH + x] >> (y % 8)) & 1;
}

void canvas_set_color(Canvas* canvas, Color color) {
    u8g2_SetDrawColor(&canvas->fb, color);
}

void canvas_set_font(Canvas* canvas, Font font) {
    u8g2_SetFontMode(&canvas->fb, 1);
    switch(font) {
    case FontPrimary:
        u8g2_SetFont(&canvas->fb, u8g2_font_helvB08_tr);
        break;
    case FontSecondary:
        u8g2_SetFont(&canvas->fb, u8g2_font_haxrcorp4089_tr);
        break;
    case FontKeyboard:
        u8g2_SetFont(&canvas->fb, u8g2_font_profont11_mr);
        break;
    case FontBigNumbers:
        u8g2_SetFont(&canvas->fb, u8g2_font_profont22_tn);
        break;
    }
}

void canvas_set_bitmap_mode(Canvas* canvas, bool alpha) {
    u8g2_SetBitmapMode(&canvas->fb, alpha ? 1 : 0);
}

void canvas_draw_str(Canvas* canvas, int32_t x, int32_t y, const char* str) {
    u8g2_DrawUTF8(&canvas->fb, (u8g2_uint_t)x, (u8g2_uint_t)y, str);
}

void canvas_draw_str_aligned(
    Canvas* canvas,
    int32_t x,
    int32_t y,
    Align horizontal,
    Align vertical,
    const char* str) {
    switch(horizontal) {
    case AlignRight:
        x -= u8g2_GetStrWidth(&canvas->fb, str);
        break;
    case AlignCenter:
        x -= u8g2_GetStrWidth(&canvas->fb, str) / 2;
        break;
    default:
        break;
    }
    switch(vertical) {
    case AlignTop:
        y += u8g2_GetAscent(&canvas->fb);
        break;
    case AlignCenter:
        y += u8g2_GetAscent(&canvas->fb) / 2;
        break;
    default:
        break;
    }
    u8g2_DrawUTF8(&canvas->fb, (u8g2_uint_t)x, (u8g2_uint_t)y, str);
}

uint16_t canvas_string_width(Canvas* canvas, const char* str) {
    return u8g2_GetStrWidth(&canvas->fb, str);
}

void canvas_draw_dot(Canvas* canvas, int32_t x, int32_t y) {
    u8g2_DrawPixel(&canvas->fb, (u8g2_uint_t)x, (u8g2_uint_t)y);
}

void canvas_draw_box(Canvas* canvas, int32_t x, int32_t y, size_t width, size_t height) {
    u8g2_DrawBox(
        &canvas->fb, (u8g2_uint_t)x, (u8g2_uint_t)y, (u8g2_uint_t)width, (u8g2_uint_t)height);
}

void canvas_draw_line(Canvas* canvas, int32_t x1, int32_t y1, int32_t x2, int32_t y2) {
    u8g2_DrawLine(&canvas->fb, (u8g2_uint_t)x1, (u8g2_uint_t)y1, (u8g2_uint_t)x2, (u8g2_uint_t)y2);
}

void canvas_draw_xbm(
    Canvas* canvas,
    int32_t x,
    int32_t y,
    size_t width,
    size_t height,
    const uint8_t* bitmap) {
    u8g2_DrawXBM(
        &canvas->fb,
        (u8g2_uint_t)x,
        (u8g2_uint_t)y,
        (u8g2_uint_t)width,
        (u8g2_uint_t)height,
        bitmap);
}
