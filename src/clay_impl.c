/* Clay v0.14 implementation translation unit (compiled as C99 in core.zig).
 * Isolates CLAY_IMPLEMENTATION and C99/pedantic warnings from Termica's strict
 * C23 build flags. */
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#pragma GCC diagnostic ignored "-Wpedantic"
#endif

#define CLAY_IMPLEMENTATION
#include "clay.h"

#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
