#ifndef BARE_TEMPLATE_H
#define BARE_TEMPLATE_H
#include "bare.h"

typedef struct {
    const char *name;
    bare_str value;
    bool trusted_html; /* Allows raw substitution in web templates only. */
} bare_template_field;
#endif
