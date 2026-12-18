#include "win_icon.h"

#include <stdint.h>
#include <stdlib.h>

static uint32_t sample_color(float x, float y, BOOL active)
{
    float radius_squared = x * x + y * y;
    if (radius_squared >= 0.46f * 0.46f) {
        return 0;
    }
    if (radius_squared >= 0.39f * 0.39f) {
        return active ? 0xa65a19 : 0x373d44;
    }
    if (!active) {
        float abs_x = x < 0 ? -x : x;
        if (abs_x > 0.047f && abs_x < 0.165f && y > -0.215f && y < 0.215f) {
            return 0xe2e4e3;
        }
        return 0x646d76;
    }
    if (radius_squared < 0.18f * 0.18f) {
        return 0xfff0b2;
    }
    return y < -0.06f ? 0xf5b849 : 0xe39731;
}

static uint32_t pixel_color(int x, int y, int width, int height, BOOL active)
{
    float scale = (float)(width < height ? width : height);
    unsigned red = 0, green = 0, blue = 0, alpha = 0;
    for (int row = 0; row < 4; ++row) {
        for (int col = 0; col < 4; ++col) {
            float fx = (x + (col + 0.5f) / 4 - width / 2.0f) / scale;
            float fy = (y + (row + 0.5f) / 4 - height / 2.0f) / scale;
            uint32_t color = sample_color(fx, fy, active);
            if (color) {
                alpha += 255;
                red += (color >> 16) & 255;
                green += (color >> 8) & 255;
                blue += color & 255;
            }
        }
    }
    return ((alpha / 16u) << 24) | ((red / 16u) << 16) | ((green / 16u) << 8) | (blue / 16u);
}

HICON ka_make_icon(int width, int height, BOOL active)
{
    BITMAPINFO bitmap = {.bmiHeader = {
        .biSize = sizeof(BITMAPINFOHEADER),
        .biWidth = width,
        .biHeight = -height,
        .biPlanes = 1,
        .biBitCount = 32,
        .biCompression = BI_RGB,
    }};
    void *bits = NULL;
    HBITMAP color = CreateDIBSection(NULL, &bitmap, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!color) {
        return NULL;
    }
    uint32_t *pixels = bits;
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            *pixels++ = pixel_color(x, y, width, height, active);
        }
    }
    size_t mask_size = ((size_t)width + 15u) / 16u * 2u * (size_t)height;
    void *mask_bits = calloc(1, mask_size);
    HBITMAP mask = mask_bits ? CreateBitmap(width, height, 1, 1, mask_bits) : NULL;
    free(mask_bits);
    HICON icon = NULL;
    if (mask) {
        ICONINFO info = {.fIcon = TRUE, .hbmMask = mask, .hbmColor = color};
        icon = CreateIconIndirect(&info);
        DeleteObject(mask);
    }
    DeleteObject(color);
    return icon;
}
