#ifndef BARE_HTTP_FILES_H
#define BARE_HTTP_FILES_H
#include "bare_files.h"

struct bare_file_body {
    int fd;
    size_t offset, length;
};

#endif
