// SPDX-FileCopyrightText: 2019 Phillip Burgess for Adafruit Industries
// SPDX-License-Identifier: MIT
//
// ESP-IDF port of the Hazel settings, animation and renderer in Adafruit's
// M4_Eyes. See licenses/Adafruit-M4-Eyes.md for the original attribution.

#include "m4_eyes.h"

#include <math.h>
#include <stdbool.h>
#include <stddef.h>

#include "dualeye_lcd.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_random.h"

extern const uint8_t iris_bmp[] asm("_binary_iris_bmp_start");
extern const uint8_t iris_end[] asm("_binary_iris_bmp_end");
extern const uint8_t sclera_bmp[] asm("_binary_sclera_bmp_start");
extern const uint8_t sclera_end[] asm("_binary_sclera_bmp_end");
extern const uint8_t upper_bmp[] asm("_binary_upper_bmp_start");
extern const uint8_t upper_end[] asm("_binary_upper_bmp_end");
extern const uint8_t lower_bmp[] asm("_binary_lower_bmp_start");
extern const uint8_t lower_end[] asm("_binary_lower_bmp_end");

enum {
    CENTER = LCD_SIZE / 2,
    EYE_RADIUS = 125,
    IRIS_RADIUS = 60,
    MAP_RADIUS = 236, // round(eye radius * pi * 0.6 coverage)
    MAP_SIZE = MAP_RADIUS * 2,
    ANGLE_STEPS = 1024,
    IRIS_LEVELS = 7,
};

static const float HALF_PI = 1.57079632679f;

typedef struct {
    const uint8_t *pixels;
    int width;
    int height;
    size_t stride;
} bmp_t;

typedef struct {
    uint16_t *pixels;
    int width;
    int height;
} texture_t;

typedef struct {
    uint16_t angle;
    int16_t distance;
} polar_t;

typedef struct {
    int16_t x;
    int16_t y;
} warp_t;

typedef struct {
    int x;
    int y;
    int pupil_scale;
    float upper_factor;
    float lower_factor;
    uint8_t min_y[LCD_SIZE];
    uint8_t max_y[LCD_SIZE];
} eye_frame_t;

typedef struct { float x, y; } point_t;

static texture_t iris, sclera;
static uint8_t upper_open[LCD_SIZE], upper_closed[LCD_SIZE];
static uint8_t lower_open[LCD_SIZE], lower_closed[LCD_SIZE];
static polar_t (*polar_map)[MAP_SIZE];
static warp_t (*screen_warp)[LCD_SIZE];
static eye_frame_t eyes[LCD_COUNT];

static struct {
    point_t start;
    point_t target;
    int64_t since;
    int64_t next_saccade;
    int duration;
    bool moving;
} gaze;
static int64_t next_blink;
static int64_t blink_start;
static int blink_close_time;
static bool blink_opening;
static bool blink_active;
static float iris_prev[IRIS_LEVELS], iris_next[IRIS_LEVELS];
static unsigned iris_frame;

static uint16_t rgb565_wire(unsigned r, unsigned g, unsigned b)
{
    return __builtin_bswap16(((r & 0xf8) << 8) | ((g & 0xfc) << 3) | (b >> 3));
}

static uint32_t read_le32(const uint8_t *bytes)
{
    return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8)
         | ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

static void *alloc_psram(size_t bytes)
{
    void *memory = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    ESP_ERROR_CHECK(memory ? ESP_OK : ESP_ERR_NO_MEM);
    return memory;
}

static bmp_t read_bmp(const uint8_t *data, const uint8_t *end, unsigned depth)
{
    // The bundled textures are uncompressed bottom-up BMPs with a 40-byte DIB.
    const size_t size = (uintptr_t)end - (uintptr_t)data;
    ESP_ERROR_CHECK(size >= 54 && data[0] == 'B' && data[1] == 'M'
                    && read_le32(data + 14) == 40 && data[26] == 1
                    && data[27] == 0 && data[28] == depth && data[29] == 0
                    && read_le32(data + 30) == 0 ? ESP_OK : ESP_ERR_INVALID_ARG);
    const uint32_t width = read_le32(data + 18);
    const uint32_t height = read_le32(data + 22);
    const uint32_t offset = read_le32(data + 10);
    ESP_ERROR_CHECK(width > 0 && width <= 4096 && height > 0 && height <= 4096
                    && offset >= (depth == 1 ? 62 : 54) && offset <= size
                    ? ESP_OK : ESP_ERR_INVALID_SIZE);
    const size_t stride = ((width * depth + 31) / 32) * 4;
    ESP_ERROR_CHECK(height <= (size - offset) / stride ? ESP_OK : ESP_ERR_INVALID_SIZE);
    return (bmp_t){data + offset, (int)width, (int)height, stride};
}

static texture_t load_texture(const uint8_t *data, const uint8_t *end)
{
    const bmp_t bmp = read_bmp(data, end, 24);
    texture_t texture = {
        .pixels = alloc_psram(bmp.width * bmp.height * sizeof(uint16_t)),
        .width = bmp.width,
        .height = bmp.height,
    };
    for (int y = 0; y < bmp.height; ++y) {
        const uint8_t *row = bmp.pixels + (bmp.height - 1 - y) * bmp.stride;
        uint16_t *out = texture.pixels + y * bmp.width;
        for (int x = 0; x < bmp.width; ++x, row += 3) {
            out[x] = rgb565_wire(row[2], row[1], row[0]);
        }
    }
    return texture;
}

static void load_lid(const uint8_t *data, const uint8_t *end,
                     uint8_t *min_y, uint8_t *max_y, int fallback)
{
    const bmp_t bmp = read_bmp(data, end, 1);
    ESP_ERROR_CHECK(bmp.width == LCD_SIZE && bmp.height == LCD_SIZE
                    ? ESP_OK : ESP_ERR_INVALID_SIZE);
    const bool white = read_le32(data + 58) > read_le32(data + 54);
    for (int x = 0; x < LCD_SIZE; ++x) {
        int first = LCD_SIZE;
        int last = fallback;
        // The BMP is bottom-up, so its physical rows already use the +Y-up
        // coordinates of the original M4_Eyes displacement map.
        for (int y = 0; y < LCD_SIZE; ++y) {
            const uint8_t byte = bmp.pixels[y * bmp.stride + x / 8];
            if (((byte >> (7 - x % 8)) & 1) == white) {
                if (first == LCD_SIZE) {
                    first = y;
                }
                last = y;
            }
        }
        min_y[x] = first == LCD_SIZE ? fallback : first;
        max_y[x] = last;
    }
}

static void build_maps(void)
{
    polar_map = alloc_psram(MAP_SIZE * sizeof(*polar_map));
    screen_warp = alloc_psram(LCD_SIZE * sizeof(*screen_warp));

    // Resolve the original four mirrored quadrants once. The ESP32-S3 has
    // room in PSRAM for a direct angle/distance lookup at every map point.
    const float iris_map_radius = asinf((float)IRIS_RADIUS / EYE_RADIUS) / HALF_PI * MAP_RADIUS;
    for (int y = 0; y < MAP_SIZE; ++y) {
        const float dy = y + 0.5f - MAP_RADIUS;
        for (int x = 0; x < MAP_SIZE; ++x) {
            const float dx = x + 0.5f - MAP_RADIUS;
            const float radius = sqrtf(dx * dx + dy * dy);
            polar_t *pixel = &polar_map[y][x];
            if (radius > MAP_RADIUS) {
                pixel->angle = 0;
                pixel->distance = -128;
                continue;
            }
            const unsigned angle = (unsigned)((atan2f(dx, dy) + 4 * HALF_PI)
                                                * (ANGLE_STEPS / (4 * HALF_PI)));
            pixel->angle = angle & (ANGLE_STEPS - 1);
            if (radius > iris_map_radius) {
                pixel->distance = (int)(127 * (MAP_RADIUS - radius) /
                                        (MAP_RADIUS - iris_map_radius));
            } else {
                pixel->distance = (int)(-127 * (iris_map_radius - radius) / iris_map_radius) - 1;
            }
        }
    }

    for (int row = 0; row < LCD_SIZE; ++row) {
        const float dy = CENTER - row - 0.5f;
        for (int x = 0; x < LCD_SIZE; ++x) {
            const float dx = x + 0.5f - CENTER;
            const float radius = sqrtf(dx * dx + dy * dy);
            warp_t *point = &screen_warp[row][x];
            if (radius > EYE_RADIUS) {
                *point = (warp_t){INT16_MIN, 0};
            } else {
                const float scale = asinf(radius / EYE_RADIUS) / HALF_PI * MAP_RADIUS / radius;
                point->x = (int)(dx * scale + MAP_RADIUS);
                point->y = (int)(dy * scale + MAP_RADIUS);
            }
        }
    }
}

void m4_eyes_init(void)
{
    iris = load_texture(iris_bmp, iris_end);
    sclera = load_texture(sclera_bmp, sclera_end);
    load_lid(upper_bmp, upper_end, upper_closed, upper_open, LCD_SIZE - 1);
    load_lid(lower_bmp, lower_end, lower_open, lower_closed, 0);
    build_maps();
}

static int random_between(int min, int max)
{
    return min + esp_random() % (uint32_t)(max - min);
}

static point_t random_position(float radius)
{
    const float x = radius * random_between(-1000, 1001) / 1000.0f;
    const float height = sqrtf(fmaxf(0, radius * radius - x * x));
    return (point_t){x, height * random_between(-1000, 1001) / 1000.0f};
}

static point_t update_gaze(int64_t now)
{
    const int64_t elapsed = now - gaze.since;
    if (gaze.moving && elapsed < gaze.duration) {
        const float t = (float)elapsed / gaze.duration;
        const float ease = t * t * (3 - 2 * t);
        return (point_t){
            gaze.start.x + (gaze.target.x - gaze.start.x) * ease,
            gaze.start.y + (gaze.target.y - gaze.start.y) * ease,
        };
    }
    if (gaze.moving) {
        gaze.moving = false;
        gaze.start = gaze.target;
        gaze.since = now;
        gaze.duration = random_between(35000, 1000000);
        if (!gaze.next_saccade) {
            gaze.next_saccade = now + random_between(gaze.duration, 3000000);
        }
    } else if (elapsed >= gaze.duration) {
        const float travel = MAP_SIZE - LCD_SIZE * HALF_PI;
        if (now >= gaze.next_saccade) {
            gaze.target = random_position(travel * 0.75f);
            gaze.duration = random_between(83000, 166000);
            gaze.next_saccade = 0;
        } else {
            const point_t micro = random_position(travel * 0.07f);
            gaze.target = (point_t){gaze.start.x + micro.x, gaze.start.y + micro.y};
            gaze.duration = random_between(7000, 25000);
        }
        gaze.since = now;
        gaze.moving = true;
    }
    return gaze.start;
}

static float update_blink(int64_t now)
{
    if (!blink_active && now >= next_blink) {
        blink_active = true;
        blink_opening = false;
        blink_start = now;
        blink_close_time = random_between(36000, 72000);
        next_blink = now + blink_close_time * 3 + random_between(0, 4000000);
    }
    if (!blink_active) {
        return 0;
    }
    const int64_t elapsed = now - blink_start;
    if (!blink_opening) {
        if (elapsed < blink_close_time) {
            return (float)elapsed / blink_close_time;
        }
        blink_opening = true;
        blink_start = now;
        return 1;
    }
    if (elapsed < blink_close_time * 2) {
        return 1 - (float)elapsed / (blink_close_time * 2);
    }
    blink_active = false;
    return 0;
}

static int update_pupil(void)
{
    float sum = 0.5f;
    for (unsigned level = 0; level < IRIS_LEVELS; ++level) {
        const unsigned period = 1u << (level + 1);
        const float fraction = (float)(iris_frame % period) / period;
        float noise = iris_next[level];
        if (fraction == 0) {
            iris_prev[level] = noise;
            iris_next[level] = random_between(-500, 501) / 1000.0f;
        } else {
            noise = iris_prev[level] + (noise - iris_prev[level]) * fraction;
        }
        sum += noise / (1u << (IRIS_LEVELS - level));
    }
    iris_frame = (iris_frame + 1) % (1u << IRIS_LEVELS);
    const float factor = 0.45f + sum * 0.35f;
    return (int)(iris.height * 256 / factor);
}

static int clip_screen(int value)
{
    return value < 0 ? 0 : (value >= LCD_SIZE ? LCD_SIZE - 1 : value);
}

void m4_eyes_update(int64_t now)
{
    const point_t target = update_gaze(now);
    const float openness = 1 - update_blink(now);
    const int pupil = update_pupil();

    for (unsigned eye = 0; eye < LCD_COUNT; ++eye) {
        eye_frame_t *frame = &eyes[eye];
        frame->x = (int)(target.x + (eye == 0 ? -7 : 7));
        frame->y = (int)target.y;
        frame->pupil_scale = pupil;

        // Eyelids follow the pupil. The second eye uses the mirrored masks.
        int x = clip_screen(CENTER + (int)(-sinf((float)frame->x / MAP_RADIUS)
                                           * HALF_PI * EYE_RADIUS));
        if (eye == 1) {
            x = LCD_SIZE - 1 - x;
        }
        const int y = CENTER + IRIS_RADIUS / 2
                    + (int)(-sinf((float)frame->y / MAP_RADIUS) * HALF_PI * EYE_RADIUS);
        const int range = upper_open[x] - upper_closed[x];
        const float upper = range > 0 ? fminf(1, fmaxf(0, (float)(y - upper_closed[x]) / range))
                                      : (y >= upper_open[x]);
        frame->upper_factor = frame->upper_factor * 0.6f + upper * 0.4f;
        frame->lower_factor = frame->lower_factor * 0.6f + (1 - upper) * 0.4f;

        for (int col = 0; col < LCD_SIZE; ++col) {
            const int lid = eye == 0 ? col : LCD_SIZE - 1 - col;
            frame->min_y[col] = clip_screen(lower_closed[lid] + (int)(0.5f +
                openness * frame->lower_factor * (lower_open[lid] - lower_closed[lid])));
            frame->max_y[col] = clip_screen(upper_closed[lid] + (int)(0.5f +
                openness * frame->upper_factor * (upper_open[lid] - upper_closed[lid])));
        }
    }
}

void m4_eyes_render(unsigned eye, int first_row, uint16_t *pixels)
{
    const eye_frame_t *frame = &eyes[eye];
    const uint16_t back = rgb565_wire(140, 40, 20);
    for (int row = first_row; row < first_row + LCD_STRIPE_ROWS; ++row) {
        const int y = LCD_SIZE - 1 - row;
        for (int x = 0; x < LCD_SIZE; ++x) {
            const warp_t point = screen_warp[row][x];
            uint16_t color = 0;
            if (y >= frame->min_y[x] && y <= frame->max_y[x] &&
                frame->min_y[x] < frame->max_y[x] && point.x != INT16_MIN) {
                const int mx = point.x + frame->x;
                const int my = point.y + frame->y;
                color = back;
                if ((unsigned)mx < MAP_SIZE && (unsigned)my < MAP_SIZE) {
                    const polar_t polar = polar_map[my][mx];
                    if (polar.distance >= 0) {
                        const int tx = polar.angle * sclera.width / ANGLE_STEPS;
                        const int ty = polar.distance * sclera.height / 128;
                        color = sclera.pixels[ty * sclera.width + tx];
                    } else if (polar.distance > -128) {
                        const int tx = polar.angle * iris.width / ANGLE_STEPS;
                        const int ty = -polar.distance * frame->pupil_scale / 32768;
                        color = ty < iris.height ? iris.pixels[ty * iris.width + tx] : 0;
                    }
                }
            }
            *pixels++ = color;
        }
    }
}
