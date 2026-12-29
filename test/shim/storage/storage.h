/** Host stand-in for the Flipper storage API, on top of stdio. */
#pragma once

#include <furi.h>

/* The app's folders on the SD card: set by the Makefile */
#define APP_ASSETS_PATH(path)        SHIM_ASSETS_DIR "/" path
#define APP_DATA_PATH(path)          SHIM_DATA_DIR "/" path
#define STORAGE_APP_DATA_PATH_PREFIX SHIM_DATA_DIR

typedef struct Storage Storage;
typedef struct File File;

typedef enum {
    FSAM_READ = 1,
    FSAM_WRITE = 2,
} FS_AccessMode;

typedef enum {
    FSOM_OPEN_EXISTING = 1,
    FSOM_OPEN_ALWAYS = 2,
    FSOM_OPEN_APPEND = 4,
    FSOM_CREATE_ALWAYS = 16,
} FS_OpenMode;

typedef struct {
    uint8_t flags;
    uint64_t size;
} FileInfo;

bool file_info_is_dir(const FileInfo* info);

File* storage_file_alloc(Storage* storage);
void storage_file_free(File* file);
bool storage_file_open(File* file, const char* path, FS_AccessMode access, FS_OpenMode mode);
bool storage_file_close(File* file);
size_t storage_file_read(File* file, void* buffer, size_t size);
size_t storage_file_write(File* file, const void* buffer, size_t size);
bool storage_file_seek(File* file, uint32_t offset, bool from_start);
uint64_t storage_file_size(File* file);

bool storage_dir_open(File* file, const char* path);
bool storage_dir_close(File* file);
bool storage_dir_read(File* file, FileInfo* info, char* name, uint16_t name_length);
