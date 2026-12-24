// @file qr_svg.h
// Role: device-side QR rendering for Matter pairing payloads (SVG + matrix API).
// Scope: byte mode, ECC M, v2/v3, mask 0; validated with an external decoder.
// See docs/HTTP_API.md (/api/qr) and docs/CODE_MAP.md.

// qr_svg.h - minimal QR-code renderer for Matter setup payloads.
//
// Scope is deliberately tiny: byte mode, ECC level M, versions 2 and 3
// (25x25 / 29x29), mask 0. That covers every string this device shows -
// the setup payload "MT:Y..." and the temporary one from a commissioning
// window, both 22..42 bytes. Keeping one block per version avoids the
// interleaving tables entirely.
#pragma once

#include <stddef.h>

/* Render `text` as an SVG image into `out` (NUL terminated).
 * Returns the number of characters written (excluding NUL), or -1 when the
 * text does not fit or the buffer is too small. */
int qr_svg_build(const char *text, char *out, size_t out_len);

/* Same encoding, but hand back the raw module matrix (1 = dark).
 * `*size` receives the edge length. Returns 0 on success, -1 on error. */
int qr_matrix_build(const char *text, unsigned char *modules, int max_size, int *size);
