/** Host stand-in for the parts of furi the app's file and drawing code uses. */
#pragma once

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FURI_PACKED __attribute__((packed))
#define UNUSED(x)   (void)(x)
#define COUNT_OF(x) (sizeof(x) / sizeof(x[0]))

#define furi_check(condition)                                                                   \
    do {                                                                                        \
        if(!(condition)) {                                                                      \
            fprintf(stderr, "furi_check failed: %s (%s:%d)\n", #condition, __FILE__, __LINE__); \
            abort();                                                                            \
        }                                                                                       \
    } while(0)

#define FURI_LOG_E(tag, ...) shim_log(tag, __VA_ARGS__)
#define FURI_LOG_W(tag, ...) shim_log(tag, __VA_ARGS__)
#define FURI_LOG_I(tag, ...) shim_log(tag, __VA_ARGS__)
void shim_log(const char* tag, const char* format, ...) __attribute__((format(printf, 2, 3)));

typedef struct FuriString FuriString;

FuriString* furi_string_alloc(void);
void furi_string_free(FuriString* string);
void furi_string_reset(FuriString* string);
void furi_string_push_back(FuriString* string, char c);
void furi_string_utf8_push(FuriString* string, uint32_t unicode);
void furi_string_cat(FuriString* string, const char* text);
int furi_string_printf(FuriString* string, const char* format, ...)
    __attribute__((format(printf, 2, 3)));
int furi_string_cat_printf(FuriString* string, const char* format, ...)
    __attribute__((format(printf, 2, 3)));
void furi_string_replace_all(FuriString* string, const char* needle, const char* replace);
const char* furi_string_get_cstr(const FuriString* string);
size_t furi_string_size(const FuriString* string);
