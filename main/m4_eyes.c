// SPDX-FileCopyrightText: 2019 Phillip Burgess for Adafruit Industries
// SPDX-License-Identifier: MIT
//
// ESP-IDF port of the Hazel settings, animation and renderer in Adafruit's
// M4_Eyes. See licenses/Adafruit-M4-Eyes.md for the original attribution.

#include "m4_eyes.h"

#include <math.h>
#include <stdbool.h>
#include <stddef.h>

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

typedef struct {
    int64_t phase_start;
    int close_time;
    bool active;
    bool opening;
} blink_t;

typedef struct {
    texture_t iris[LCD_COUNT], sclera[LCD_COUNT];
    uint8_t upper_open[LCD_SIZE], upper_closed[LCD_SIZE];
    uint8_t lower_open[LCD_SIZE], lower_closed[LCD_SIZE];
    bool has_upper, has_lower;
    int eye_radius, iris_radius;
    uint16_t pupil[LCD_COUNT], background[LCD_COUNT], eyelid_color;
} eye_design_t;

static eye_design_t active, pending;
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
static blink_t auto_blink, live_blinks[LCD_COUNT];
static m4_eyes_mode_t previous_mode;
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

static bool read_bmp(workshop_file_t file, unsigned depth, bmp_t *bmp)
{
    const uint8_t *data = file.data;
    if (file.size < 54 || data[0] != 'B' || data[1] != 'M' ||
        read_le32(data + 14) != 40 || data[26] != 1 || data[27] != 0 ||
        data[28] != depth || data[29] != 0 || read_le32(data + 30) != 0) {
        return false;
    }
    const uint32_t width = read_le32(data + 18);
    const uint32_t height = read_le32(data + 22);
    const uint32_t offset = read_le32(data + 10);
    if (width == 0 || width > 1024 || height == 0 || height > 512 ||
        offset < (depth == 1 ? 62 : 54) || offset > file.size) {
        return false;
    }
    const size_t stride = ((width * depth + 31) / 32) * 4;
    if (height > (file.size - offset) / stride) {
        return false;
    }
    *bmp = (bmp_t){data + offset, (int)width, (int)height, stride};
    return true;
}

static esp_err_t load_texture(workshop_file_t file, texture_t *texture)
{
    bmp_t bmp;
    if (!read_bmp(file, 24, &bmp)) {
        return ESP_ERR_INVALID_ARG;
    }
    *texture = (texture_t){
        .pixels = heap_caps_malloc(bmp.width * bmp.height * sizeof(uint16_t),
                                   MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT),
        .width = bmp.width,
        .height = bmp.height,
    };
    if (!texture->pixels) {
        return ESP_ERR_NO_MEM;
    }
    for (int y = 0; y < bmp.height; ++y) {
        const uint8_t *row = bmp.pixels + (bmp.height - 1 - y) * bmp.stride;
        uint16_t *out = texture->pixels + y * bmp.width;
        for (int x = 0; x < bmp.width; ++x, row += 3) {
            out[x] = rgb565_wire(row[2], row[1], row[0]);
        }
    }
    return ESP_OK;
}

static bool load_lid(workshop_file_t file,
                     uint8_t *min_y, uint8_t *max_y, int fallback)
{
    bmp_t bmp;
    if (!read_bmp(file, 1, &bmp) || bmp.width != LCD_SIZE || bmp.height != LCD_SIZE) {
        return false;
    }
    const bool white = read_le32(file.data + 58) > read_le32(file.data + 54);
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
    return true;
}

static void build_maps(void)
{
    // Resolve the original four mirrored quadrants once. The ESP32-S3 has
    // room in PSRAM for a direct angle/distance lookup at every map point.
    const float iris_map_radius = asinf((float)active.iris_radius / active.eye_radius)
                                  / HALF_PI * MAP_RADIUS;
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
            if (radius > active.eye_radius) {
                *point = (warp_t){INT16_MIN, 0};
            } else {
                const float scale = asinf(radius / active.eye_radius) / HALF_PI * MAP_RADIUS / radius;
                point->x = (int)(dx * scale + MAP_RADIUS);
                point->y = (int)(dy * scale + MAP_RADIUS);
            }
        }
    }
}

static void release_textures(eye_design_t *design)
{
    if (design->iris[1].pixels != design->iris[0].pixels) {
        heap_caps_free(design->iris[1].pixels);
    }
    if (design->sclera[1].pixels != design->sclera[0].pixels) {
        heap_caps_free(design->sclera[1].pixels);
    }
    heap_caps_free(design->iris[0].pixels);
    heap_caps_free(design->sclera[0].pixels);
    *design = (eye_design_t){0};
}

esp_err_t m4_eyes_prepare(const workshop_profile_t *profile)
{
    esp_err_t err;
    pending.eye_radius = profile->eye_radius;
    pending.iris_radius = profile->iris_radius;
    pending.eyelid_color = rgb565_wire(profile->eyelid_color[0], profile->eyelid_color[1],
                                       profile->eyelid_color[2]);
    pending.has_upper = profile->upper.size != 0;
    pending.has_lower = profile->lower.size != 0;
    if ((pending.has_upper && !load_lid(profile->upper, pending.upper_closed,
                                         pending.upper_open, LCD_SIZE - 1)) ||
        (pending.has_lower && !load_lid(profile->lower, pending.lower_open,
                                         pending.lower_closed, 0))) {
        return ESP_ERR_INVALID_ARG;
    }
    for (unsigned eye = 0; eye < LCD_COUNT; ++eye) {
        const uint8_t *pupil = profile->pupil[eye];
        const uint8_t *back = profile->background[eye];
        pending.pupil[eye] = rgb565_wire(pupil[0], pupil[1], pupil[2]);
        pending.background[eye] = rgb565_wire(back[0], back[1], back[2]);
        if (eye && profile->iris[eye].data == profile->iris[0].data) {
            pending.iris[eye] = pending.iris[0];
        } else if ((err = load_texture(profile->iris[eye], &pending.iris[eye])) != ESP_OK) {
            goto fail;
        }
        if (eye && profile->sclera[eye].data == profile->sclera[0].data) {
            pending.sclera[eye] = pending.sclera[0];
        } else if ((err = load_texture(profile->sclera[eye], &pending.sclera[eye])) != ESP_OK) {
            goto fail;
        }
    }
    return ESP_OK;
fail:
    m4_eyes_discard();
    return err;
}

void m4_eyes_discard(void)
{
    release_textures(&pending);
}

void m4_eyes_apply(void)
{
    const bool geometry_changed = active.eye_radius != pending.eye_radius ||
                                  active.iris_radius != pending.iris_radius;
    release_textures(&active);
    active = pending;
    pending = (eye_design_t){0};
    if (geometry_changed) {
        build_maps();
    }
}

workshop_profile_t m4_eyes_builtin_profile(void)
{
    workshop_file_t iris = {iris_bmp, (uintptr_t)iris_end - (uintptr_t)iris_bmp};
    workshop_file_t sclera = {sclera_bmp, (uintptr_t)sclera_end - (uintptr_t)sclera_bmp};
    return (workshop_profile_t){
        .eye_radius = EYE_RADIUS, .iris_radius = IRIS_RADIUS,
        .iris = {iris, iris}, .sclera = {sclera, sclera},
        .upper = {upper_bmp, (uintptr_t)upper_end - (uintptr_t)upper_bmp},
        .lower = {lower_bmp, (uintptr_t)lower_end - (uintptr_t)lower_bmp},
        .background = {{140, 40, 20}, {140, 40, 20}},
        .sound_on = true, .volume = 60,
    };
}

void m4_eyes_init(void)
{
    const workshop_profile_t hazel = m4_eyes_builtin_profile();
    polar_map = alloc_psram(MAP_SIZE * sizeof(*polar_map));
    screen_warp = alloc_psram(LCD_SIZE * sizeof(*screen_warp));
    ESP_ERROR_CHECK(m4_eyes_prepare(&hazel));
    m4_eyes_apply();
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

static void start_blink(blink_t *blink, int64_t now, int close_time)
{
    *blink = (blink_t){.phase_start = now, .close_time = close_time, .active = true};
}

static float blink_closure(blink_t *blink, int64_t now)
{
    if (!blink->active) {
        return 0;
    }
    const int64_t elapsed = now - blink->phase_start;
    if (!blink->opening) {
        if (elapsed < blink->close_time) {
            return (float)elapsed / blink->close_time;
        }
        blink->opening = true;
        blink->phase_start = now;
        return 1;
    }
    if (elapsed < blink->close_time * 2) {
        return 1 - (float)elapsed / (blink->close_time * 2);
    }
    blink->active = false;
    return 0;
}

static point_t live_gaze(m4_eyes_position_t position)
{
    // Map the touch axes to a straight-line displacement in the displayed image.
    // The texture sampler moves in the opposite direction to the visible iris.
    const float x = -(float)position.x / M4_EYES_GAZE_LIMIT * 0.42f;
    const float y = (float)position.y / M4_EYES_GAZE_LIMIT * 0.42f;
    const float distance = hypotf(x, y);
    const float scale = distance > 0 ? asinf(distance) / HALF_PI * MAP_RADIUS / distance : 0;
    return (point_t){x * scale, y * scale};
}

static float update_pupil(void)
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
    return factor;
}

static int clip_screen(int value)
{
    return value < 0 ? 0 : (value >= LCD_SIZE ? LCD_SIZE - 1 : value);
}

bool m4_eyes_update(int64_t now, const m4_eyes_control_t *control)
{
    const bool automatic = control->mode == M4_EYES_AUTO;
    if (automatic && previous_mode != M4_EYES_AUTO) {
        gaze.start = (point_t){
            (eyes[0].x + eyes[1].x) * 0.5f,
            (eyes[0].y + eyes[1].y) * 0.5f,
        };
        gaze.moving = false;
        gaze.since = now;
        gaze.duration = 0;
        gaze.next_saccade = 0;
        auto_blink = (blink_t){0};
        next_blink = now + random_between(500000, 2000000);
    }
    if (control->mode_changed || previous_mode != control->mode) {
        for (unsigned eye = 0; eye < LCD_COUNT; ++eye) {
            live_blinks[eye] = (blink_t){0};
        }
    }
    previous_mode = control->mode;

    point_t target = {0};
    float auto_closure = 0;
    bool blink_started = false;
    if (automatic) {
        target = update_gaze(now);
        if (!auto_blink.active && now >= next_blink) {
            start_blink(&auto_blink, now, random_between(36000, 72000));
            next_blink = now + auto_blink.close_time * 3 + random_between(0, 4000000);
            blink_started = true;
        }
        auto_closure = blink_closure(&auto_blink, now);
    }
    const float pupil = update_pupil();

    for (unsigned eye = 0; eye < LCD_COUNT; ++eye) {
        eye_frame_t *frame = &eyes[eye];
        float openness = 1 - auto_closure;
        if (automatic) {
            frame->x = (int)(target.x + (eye == 0 ? -7 : 7));
            frame->y = (int)target.y;
        } else {
            const point_t position = live_gaze(control->position[eye]);
            frame->x = lroundf(position.x);
            frame->y = lroundf(position.y);
            blink_t *blink = &live_blinks[eye];
            openness = 1 - blink_closure(blink, now);
            if (!blink->active && control->blink_close_ms[eye]) {
                start_blink(blink, now, control->blink_close_ms[eye] * 1000);
                blink_started = true;
            }
        }
        frame->pupil_scale = (int)(active.iris[eye].height * 256 / pupil);

        // Eyelids follow the pupil. The second eye uses the mirrored masks.
        int x = clip_screen(CENTER + (int)(-sinf((float)frame->x / MAP_RADIUS)
                                           * HALF_PI * active.eye_radius));
        if (eye == 1) {
            x = LCD_SIZE - 1 - x;
        }
        const int y = CENTER + active.iris_radius / 2
                    + (int)(-sinf((float)frame->y / MAP_RADIUS) * HALF_PI * active.eye_radius);
        const int range = active.upper_open[x] - active.upper_closed[x];
        const float upper = !active.has_upper ? 0 : range > 0 ?
                            fminf(1, fmaxf(0, (float)(y - active.upper_closed[x]) / range)) :
                            y >= active.upper_open[x];
        frame->upper_factor = frame->upper_factor * 0.6f + upper * 0.4f;
        frame->lower_factor = frame->lower_factor * 0.6f + (1 - upper) * 0.4f;

        for (int col = 0; col < LCD_SIZE; ++col) {
            const int lid = eye == 0 ? col : LCD_SIZE - 1 - col;
            frame->min_y[col] = active.has_lower ? clip_screen(active.lower_closed[lid] + (int)(0.5f +
                openness * frame->lower_factor * (active.lower_open[lid] - active.lower_closed[lid]))) : 0;
            frame->max_y[col] = active.has_upper ? clip_screen(active.upper_closed[lid] + (int)(0.5f +
                openness * frame->upper_factor * (active.upper_open[lid] - active.upper_closed[lid]))) : LCD_SIZE - 1;
        }
    }
    return (active.has_upper || active.has_lower) && blink_started;
}

void m4_eyes_render(unsigned eye, int first_row, uint16_t *pixels)
{
    const eye_frame_t *frame = &eyes[eye];
    const texture_t iris = active.iris[eye];
    const texture_t sclera = active.sclera[eye];
    for (int row = first_row; row < first_row + LCD_STRIPE_ROWS; ++row) {
        const int y = LCD_SIZE - 1 - row;
        for (int x = 0; x < LCD_SIZE; ++x) {
            const warp_t point = screen_warp[row][x];
            uint16_t color = 0;
            const bool exposed = y >= frame->min_y[x] && y <= frame->max_y[x] &&
                                 frame->min_y[x] < frame->max_y[x];
            if (exposed && point.x != INT16_MIN) {
                const int mx = point.x + frame->x;
                const int my = point.y + frame->y;
                color = active.background[eye];
                if ((unsigned)mx < MAP_SIZE && (unsigned)my < MAP_SIZE) {
                    const polar_t polar = polar_map[my][mx];
                    if (polar.distance >= 0) {
                        const int tx = polar.angle * sclera.width / ANGLE_STEPS;
                        const int ty = polar.distance * sclera.height / 128;
                        color = sclera.pixels[ty * sclera.width + tx];
                    } else if (polar.distance > -128) {
                        const int tx = polar.angle * iris.width / ANGLE_STEPS;
                        const int ty = -polar.distance * frame->pupil_scale / 32768;
                        color = ty < iris.height ? iris.pixels[ty * iris.width + tx] : active.pupil[eye];
                    }
                }
            } else if (!exposed && active.eyelid_color) {
                const int dx = 2 * x + 1 - LCD_SIZE;
                const int dy = 2 * y + 1 - LCD_SIZE;
                if (dx * dx + dy * dy <= LCD_SIZE * LCD_SIZE) {
                    color = active.eyelid_color;
                }
            }
            *pixels++ = color;
        }
    }
}
