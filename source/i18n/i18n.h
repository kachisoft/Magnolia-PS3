#pragma once

// Magnolia's interface uses the authored English strings.
static inline const char *tr(const char *text) { return text; }
#define TR(s)  tr(s)
#define TRN(s) (s)
