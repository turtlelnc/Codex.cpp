#include "plugin_abi.h"

extern "C" __attribute__((import_module("core"), import_name("read_selected_file")))
int read_selected_file(unsigned char* buffer, unsigned capacity, unsigned* length);

extern "C" __attribute__((export_name(PLUGIN_ENTRY)))
int count_bytes() {
    static unsigned char buffer[PLUGIN_BUFFER_BYTES];
    unsigned length = 0;
    switch (read_selected_file(buffer, sizeof(buffer), &length)) {
        case CORE_READ_OK: return static_cast<int>(length);
        case CORE_READ_DENIED: return PLUGIN_STATUS_DENIED;
        case CORE_READ_INVALID_BUFFER: return PLUGIN_STATUS_INVALID_BUFFER;
        case CORE_READ_LIMIT: return PLUGIN_STATUS_LIMIT;
        default: return PLUGIN_STATUS_FAILURE;
    }
}
