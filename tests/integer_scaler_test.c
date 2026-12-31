#include <assert.h>
#include "../scale.c"

enum scale_size scale_size = SCALE_SIZE_NONE;
enum scale_effect scale_effect = SCALE_EFFECT_NONE;
double aspect_ratio = 4.0 / 3;
int optimize_text = 1;

static uint16_t source[242][520];
static uint16_t target[SCREEN_HEIGHT][SCREEN_WIDTH];

static void check_integer(unsigned w, unsigned h, unsigned n)
{
    memset(target, 0, sizeof(target));
    for (unsigned y = 0; y < h; y++)
        for (unsigned x = 0; x < w; x++)
            source[y][x] = (uint16_t)(1 + ((x + 71 * y) % 65534));
    scale_select_scaler(w, h, sizeof(source[0]));
    assert(dst_w == w * n && dst_h == h * n);
    scaler(w, h, sizeof(source[0]), source, target);
    unsigned left = (SCREEN_WIDTH - dst_w) / 2;
    unsigned top = (SCREEN_HEIGHT - dst_h) / 2;
    for (unsigned y = 0; y < SCREEN_HEIGHT; y++)
        for (unsigned x = 0; x < SCREEN_WIDTH; x++) {
            uint16_t expected = 0;
            if (x >= left && x < left + dst_w && y >= top && y < top + dst_h)
                expected = source[(y - top) / n][(x - left) / n];
            assert(target[y][x] == expected);
        }
}

int main(void)
{
    check_integer(256, 240, 1);
    check_integer(256, 224, 1);
    check_integer(160, 144, 1);
    check_integer(255, 120, 1);
    check_integer(160, 120, 2);
    check_integer(80, 60, 4);
    scale_select_scaler(512, 224, sizeof(source[0]));
    assert(dst_w == 320 && dst_h == 140);
    scale_size = SCALE_SIZE_ASPECT;
    scale_select_scaler(160, 144, sizeof(source[0]));
    assert(dst_w == 320 && dst_h == 240);
    scale_size = SCALE_SIZE_FULL;
    scale_select_scaler(160, 144, sizeof(source[0]));
    assert(dst_w == 320 && dst_h == 240);
    puts("Integer pixel replication checks passed");
}
