#include "brotable/brotable_c.h"

int brotable_c_header_smoke(void) {
    return bt_version_major() == BROTABLE_VERSION_MAJOR ? 0 : 1;
}
