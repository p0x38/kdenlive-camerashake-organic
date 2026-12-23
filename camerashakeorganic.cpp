#include <stdlib.h>
#include <math.h>
#include <cmath>
#include <algorithm>
#include <cstdint>
#include <cstring>   // for std::copy, std::fill
#include <cstddef>
#include <new>

// =============================================
// HARDCODED SPEED BIAS SETTING
// Range: -100 (only slowdown) to +100 (only speedup)
// Current setting: -50 (favors slowdowns)
// =============================================
#define SPEED_BIAS_PERCENT -50

// Performance safeguard: maximum blur radius (pixels)
// At radius=42 with step=2, the four passes use up to 169 samples/pixel.
#define MAX_BLUR_RADIUS 42

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

extern "C" {
    #include <frei0r.h>

    struct CameraShakeInstance {
        double params[10];          // 0: amp_x, 1: amp_y, 2: rotation,
                                    // 3: blur, 4: speed, 5: speed_noise,
                                    // 6: zoom, 7: auto_zoom,
                                    // 8: edge_smoothing, 9: seed

        unsigned int width, height;
        double scale_factor;

        // Content bounds (for edge clamping)
        int content_min_x, content_min_y;
        int content_max_x, content_max_y;

        // Cached auto‑zoom value & dirty flag
        double cached_zoom;
        bool zoom_dirty;

        // ---------- PERFORMANCE ADDITIONS ----------
        // Reusable scratch buffer for padded image (no allocation per frame)
        uint32_t* scratch_buffer;
        int scratch_capacity_w;
        int scratch_capacity_h;
        // ------------------------------------------
    };

    int f0r_init(void) { return 1; }
    void f0r_deinit(void) {}

    void f0r_get_plugin_info(f0r_plugin_info_t* info) {
        info->name = "Camera Shake Organic";
        info->author = "Modified by acc4commissions";
        info->plugin_type = F0R_PLUGIN_TYPE_FILTER;
        info->color_model = F0R_COLOR_MODEL_RGBA8888;
        info->frei0r_version = FREI0R_MAJOR_VERSION;
        info->major_version = 2;
        info->minor_version = 7;
        info->num_params = 10;
        info->explanation = "Organic irregular camera shake with noise on movement, rotation, blur, zoom and occasional speed slowdown.";
    }

    void f0r_get_param_info(f0r_param_info_t* info, int param_index) {
        static const char* names[10] = {
            "amplitude_x", "amplitude_y", "rotation", "blur",
            "speed", "speed_noise", "zoom", "auto_zoom",
            "edge_smoothing", "seed"
        };
        info->name = names[param_index];
        if (param_index == 7 || param_index == 8)
            info->type = F0R_PARAM_BOOL;
        else
            info->type = F0R_PARAM_DOUBLE;
    }

    f0r_instance_t f0r_construct(unsigned int width, unsigned int height) {
        CameraShakeInstance* inst =
            new (std::nothrow) CameraShakeInstance{};
        if (inst == nullptr)
            return nullptr;

        // Frei0r numeric parameters are normalized to [0, 1]. Keep the
        // defaults in that representation; convert to UI units when rendering.
        inst->params[0] = 8.0 / 1000.0;
        inst->params[1] = 8.0 / 1000.0;
        inst->params[2] = 2.0 / 3600.0;
        inst->params[3] = 0.0;
        inst->params[4] = 55.0 / 1000.0;
        inst->params[5] = 0.0;
        inst->params[6] = 100.0 / 400.0;
        inst->params[7] = 0.0;
        inst->params[8] = 0.0;
        inst->params[9] = 0.5;

        inst->width = width;
        inst->height = height;
        
        const double scale_x = static_cast<double>(width) / 1920.0;
        const double scale_y = static_cast<double>(height) / 1080.0;
        inst->scale_factor = std::sqrt(scale_x * scale_y);

        inst->content_min_x = 0;
        inst->content_max_x = (int)width - 1;
        inst->content_min_y = 0;
        inst->content_max_y = (int)height - 1;

        inst->cached_zoom = 1.0;
        inst->zoom_dirty = true;

        // ---------- INIT PERFORMANCE BUFFERS ----------
        inst->scratch_buffer = nullptr;
        inst->scratch_capacity_w = 0;
        inst->scratch_capacity_h = 0;
        // ----------------------------------------------

        return (f0r_instance_t)inst;
    }

    void f0r_destruct(f0r_instance_t instance) {
        if (instance == nullptr)
            return;
        
        CameraShakeInstance* inst = (CameraShakeInstance*)instance;
        delete[] inst->scratch_buffer;
        delete inst;
    }

    static inline double normalized_parameter(const CameraShakeInstance* inst, int index) {
        return std::max(0.0, std::min(1.0, inst->params[index]));
    }

    static inline double parameter_value(const CameraShakeInstance* inst, int index) {
        const double value = normalized_parameter(inst, index);
        switch (index) {
        case 0: case 1: return value * 1000.0;           // amplitude, px
        case 2:         return value * 3600.0;           // rotation, 0.1 degrees
        case 3:         return value * 100.0;            // blur
        case 4:         return value * 1000.0;           // speed
        case 5:         return value * 100.0;            // speed variation, percent
        case 6:         return value * 400.0;            // zoom, percent
        case 9:         return value * 2000.0 - 1000.0;  // seed / phase
        default:        return value;
        }
    }

    void f0r_set_param_value(f0r_instance_t instance, f0r_param_t param, int param_index) {
        if (instance == nullptr || param == nullptr || param_index < 0 || param_index >= 10)
            return;

        CameraShakeInstance* inst = (CameraShakeInstance*)instance;
        const double value = *((const double*)param);
        if (!std::isfinite(value))
            return;
        inst->params[param_index] = std::max(0.0, std::min(1.0, value));

        if (param_index == 0 || param_index == 1 || param_index == 2 ||
            param_index == 6 || param_index == 7) {
            inst->zoom_dirty = true;
        }
    }

    void f0r_get_param_value(f0r_instance_t instance, f0r_param_t param, int param_index) {
        if (instance == nullptr || param == nullptr || param_index < 0 || param_index >= 10)
            return;
        *((double*)param) = ((CameraShakeInstance*)instance)->params[param_index];
    }

    // ------------------------------------------------------------
    //  HELPER FUNCTIONS (unchanged logic)
    // ------------------------------------------------------------
    static inline double organic_noise(double t) {
        double n = sin(t) * 0.5 +
                   sin(t * 2.31) * 0.25 +
                   sin(t * 4.57) * 0.15 +
                   sin(t * 7.13) * 0.08;
        n += sin(t * 0.37) * 0.3;
        return n;
    }

    static inline double integral_organic_noise(double t) {
        double I = -0.5 * cos(t)
                   - (0.25 / 2.31) * cos(2.31 * t)
                   - (0.15 / 4.57) * cos(4.57 * t)
                   - (0.08 / 7.13) * cos(7.13 * t)
                   - (0.3  / 0.37) * cos(0.37 * t);
        return I;
    }

    static inline void content_clamped_smoothed_sample(const uint32_t* buf, int bw, int bh,
                                                       int min_x, int min_y, int max_x, int max_y,
                                                       double fx, double fy, uint8_t* out) {
        if (bw <= 0 || bh <= 0 ||
            min_x < 0 || min_y < 0 ||
            max_x >= bw || max_y >= bh ||
            min_x > max_x || min_y > max_y ||
            !std::isfinite(fx) || !std::isfinite(fy) ||
            fx < min_x - 1.0 || fx > max_x + 1.0 ||
            fy < min_y - 1.0 || fy > max_y + 1.0) {
            out[0] = out[1] = out[2] = out[3] = 0;
            return;
        }
        
        // Clamp before calculating interpolation weights. This prevents
        // negative weights and out-of-range neighbour coordiates.
        const double clamped_x = std::clamp(
            fx, static_cast<double>(min_x), static_cast<double>(max_x));
        const double clamped_y = std::clamp(
            fx, static_cast<double>(min_y), static_cast<double>(max_y));
        
        const int x0 = static_cast<int>(std::floor(clamped_x));
        const int y0 = static_cast<int>(std::floor(clamped_y));
        
        int x1 = std::min(x0 + 1, max_x);
        int y1 = std::min(y0 + 1, max_y);
        const double dx = clamped_x - x0;
        const double dy = clamped_y - y0;
        
        const uint8_t* p00 = (const uint8_t*)&buf[y0 * bw + x0];
        const uint8_t* p10 = (const uint8_t*)&buf[y0 * bw + x1];
        const uint8_t* p01 = (const uint8_t*)&buf[y1 * bw + x0];
        const uint8_t* p11 = (const uint8_t*)&buf[y1 * bw + x1];
        double w00 = (1.0 - dx) * (1.0 - dy);
        double w10 = dx * (1.0 - dy);
        double w01 = (1.0 - dx) * dy;
        double w11 = dx * dy;
        out[0] = (uint8_t)(p00[0]*w00 + p10[0]*w10 + p01[0]*w01 + p11[0]*w11 + 0.5);
        out[1] = (uint8_t)(p00[1]*w00 + p10[1]*w10 + p01[1]*w01 + p11[1]*w11 + 0.5);
        out[2] = (uint8_t)(p00[2]*w00 + p10[2]*w10 + p01[2]*w01 + p11[2]*w11 + 0.5);
        out[3] = (uint8_t)(p00[3]*w00 + p10[3]*w10 + p01[3]*w01 + p11[3]*w11 + 0.5);
    }

    // Fast blur using the same cross+diagonal star pattern, but radius is capped.
    static inline void fast_blur_sample(const uint32_t* buf, int bw, int bh,
                                        int min_x, int min_y, int max_x, int max_y,
                                        int ix, int iy, int blur_radius, uint8_t* out) {
        if (blur_radius <= 0) {
            content_clamped_smoothed_sample(buf, bw, bh, min_x, min_y, max_x, max_y, (double)ix, (double)iy, out);
            return;
        }
        int sum_r = 0, sum_g = 0, sum_b = 0, sum_a = 0;
        int samples = 0;
        const int step = (blur_radius > 6) ? 2 : 1;  // keep sparse for large radii

        // Horizontal
        for (int i = -blur_radius; i <= blur_radius; i += step) {
            int sx = ix + i;
            if (sx >= min_x && sx <= max_x) {
                const uint8_t* p = (const uint8_t*)&buf[iy * bw + sx];
                sum_r += p[0]; sum_g += p[1]; sum_b += p[2]; sum_a += p[3];
                samples++;
            }
        }
        // Vertical
        for (int i = -blur_radius; i <= blur_radius; i += step) {
            if (i == 0) continue;
            int sy = iy + i;
            if (sy >= min_y && sy <= max_y) {
                const uint8_t* p = (const uint8_t*)&buf[sy * bw + ix];
                sum_r += p[0]; sum_g += p[1]; sum_b += p[2]; sum_a += p[3];
                samples++;
            }
        }
        // Main diagonal (x+i, y+i)
        for (int i = -blur_radius; i <= blur_radius; i += step) {
            if (i == 0) continue;
            int sx = ix + i, sy = iy + i;
            if (sx >= min_x && sx <= max_x && sy >= min_y && sy <= max_y) {
                const uint8_t* p = (const uint8_t*)&buf[sy * bw + sx];
                sum_r += p[0]; sum_g += p[1]; sum_b += p[2]; sum_a += p[3];
                samples++;
            }
        }
        // Anti-diagonal (x+i, y-i)
        for (int i = -blur_radius; i <= blur_radius; i += step) {
            if (i == 0) continue;
            int sx = ix + i, sy = iy - i;
            if (sx >= min_x && sx <= max_x && sy >= min_y && sy <= max_y) {
                const uint8_t* p = (const uint8_t*)&buf[sy * bw + sx];
                sum_r += p[0]; sum_g += p[1]; sum_b += p[2]; sum_a += p[3];
                samples++;
            }
        }

        if (samples > 0) {
            int half = samples / 2;
            out[0] = (uint8_t)((sum_r + half) / samples);
            out[1] = (uint8_t)((sum_g + half) / samples);
            out[2] = (uint8_t)((sum_b + half) / samples);
            out[3] = (uint8_t)((sum_a + half) / samples);
        } else {
            content_clamped_smoothed_sample(buf, bw, bh, min_x, min_y, max_x, max_y, (double)ix, (double)iy, out);
        }
    }

    static int compute_blur_radius(CameraShakeInstance* inst, double t) {
        double blur_noise = organic_noise(t * 0.58);
        double normalized = (blur_noise + 1.20) / 2.40;
        double blur_factor = normalized * normalized;
        const double threshold = 0.25;
        const double compression = 0.25;
        if (blur_factor > threshold)
            blur_factor = threshold + (blur_factor - threshold) * compression;
        double adjusted = fmax(blur_factor - 0.2, 0.0);
        int radius = (int)(parameter_value(inst, 3) * adjusted * inst->scale_factor * 4);
        // Clamp to performance safeguard
        if (radius > MAX_BLUR_RADIUS) radius = MAX_BLUR_RADIUS;
        if (radius < 0) radius = 0;
        return radius;
    }

    // ------------------------------------------------------------
    //  MAIN UPDATE (Optimized)
    // ------------------------------------------------------------
    void f0r_update(f0r_instance_t instance, double time, const uint32_t* inframe, uint32_t* outframe) {
        if (instance == nullptr || inframe == nullptr || outframe == nullptr)
            return;
        
        CameraShakeInstance* inst = (CameraShakeInstance*)instance;
        const int w = inst->width;
        const int h = inst->height;
        const double scale = inst->scale_factor;

        // ---- Update cached auto‑zoom ----
        if (inst->zoom_dirty) {
            if (inst->params[7] > 0.5) {
                const double amp_x = parameter_value(inst, 0);
                const double amp_y = parameter_value(inst, 1);
                const double rot_slider = parameter_value(inst, 2);

                const double dx_max = 1.28 * amp_x;
                const double dy_max = 1.28 * amp_y;

                double theta_max = 1.28 * rot_slider * (M_PI / 1800.0);
                if (theta_max > M_PI/2.0) theta_max = M_PI/2.0;

                const double half_w = w / 2.0;
                const double half_h = h / 2.0;
                const double Rmax = sqrt(half_w*half_w + half_h*half_h);

                double theta_crit_x = atan2(half_h, half_w);
                double theta_crit_y = atan2(half_w, half_h);

                double x_ext_max, y_ext_max;
                if (theta_max >= theta_crit_x)
                    x_ext_max = Rmax;
                else
                    x_ext_max = half_w * cos(theta_max) + half_h * sin(theta_max);

                if (theta_max >= theta_crit_y)
                    y_ext_max = Rmax;
                else
                    y_ext_max = half_w * sin(theta_max) + half_h * cos(theta_max);

                x_ext_max = std::max(x_ext_max, half_w);
                y_ext_max = std::max(y_ext_max, half_h);

                double inv_scale_x = (half_w - dx_max) / x_ext_max;
                double inv_scale_y = (half_h - dy_max) / y_ext_max;
                double inv_scale = std::min(inv_scale_x, inv_scale_y);

                if (inv_scale <= 0.0) inv_scale = 0.5;
                double S = 1.0 / inv_scale;
                if (S < 1.0) S = 1.0;
                inst->cached_zoom = S;
            } else {
                inst->cached_zoom = parameter_value(inst, 6) / 100.0;
            }
            inst->zoom_dirty = false;
        }
        double effective_zoom = inst->cached_zoom;

        // ---- Edge smoothing (padding) ----
        const bool enable_padding = (inst->params[8] > 0.5);
        int padding = enable_padding ? (int)(4.0 * scale + 0.5) : 0;
        
        const uint32_t* source_buf = inframe;
        int source_w = w;
        int source_h = h;

        // ---- REUSABLE SCRATCH BUFFER (no per‑frame allocation) ----
        if (padding > 0) {
            const int padded_w = w + padding * 2;
            const int padded_h = h + padding * 2;
            const std::size_t padded_pixel_count =
                static_cast<std::size_t>(padded_w) *
                static_cast<std::size_t>(padded_h);
            
            // Reallocate only if capacity is too small
            if (inst->scratch_buffer == nullptr ||
                inst->scratch_capacity_w < padded_w ||
                inst->scratch_capacity_h < padded_h) {
                uint32_t* replacement =
                    new (std::nothrow) uint32_t[padded_pixel_count];
                
                if (replacement == nullptr) {
                    // Continue without edge padding if allocation fails.
                    padding = 0;
                } else {
                    delete[] inst->scratch_buffer;
                    inst->scratch_buffer = replacement;
                    inst->scratch_capacity_w = padded_w;
                    inst->scratch_capacity_h = padded_h;
                }
            }
            
            if (padding > 0) {
                std::fill(
                    inst->scratch_buffer,
                    inst->scratch_buffer + padded_pixel_count,
                    0u);
                
                for (int y = 0; y < h; ++y) {
                    std::copy(
                        inframe + y * w,
                        inframe + (y + 1) * w,
                        inst->scratch_buffer + (y + padding) * padded_w + padding);
                }
            
                source_buf = inst->scratch_buffer;
                source_w = padded_w;
                source_h = padded_h;
            }
        }

        // The valid content is the input frame rectangle. Padding, when
        // enabled, surrounds it with transparent pixels.
        // Recalculate these coordinates every frame because dimensions and
        // padding describe the current input, not its pixel contents.
        inst->content_min_x = padding;
        inst->content_min_y = padding;
        inst->content_max_x = padding + w - 1;
        inst->content_max_y = padding + h - 1;

        // ---- Speed modulation ----
        const double speed_factor = parameter_value(inst, 4) / 25.0;
        double speed_noise_percent = parameter_value(inst, 5);
        double bias_percent = std::max(-100.0, std::min(100.0, (double)SPEED_BIAS_PERCENT));
        double half_range = (speed_noise_percent / 100.0) * 0.5;
        double shift = half_range * (bias_percent / 100.0);
        const double seed = parameter_value(inst, 9);
        double phase_t = time * speed_factor * 0.50 + seed * 0.1; // the fluctuation tempo = 0.nn of the main speed.
        const double NOISE_PEAK = 1.28;
        double base_t = time * speed_factor * (1.0 + shift) + seed;
        double integral_term = (half_range / (NOISE_PEAK * 0.50)) * integral_organic_noise(phase_t); // the fluctuation tempo = 0.nn of the main speed.
        double final_t = base_t + integral_term;

        // ---- Shake & rotation ----
        const double shake_x = organic_noise(final_t) * parameter_value(inst, 0);
        const double shake_y = organic_noise(final_t * 1.13) * parameter_value(inst, 1);
        const double max_angle = parameter_value(inst, 2) * (M_PI / 1800.0);
        const double theta = organic_noise(final_t * 0.72) * max_angle;
        const double cos_t = cos(-theta);
        const double sin_t = sin(-theta);

        int blur_radius = compute_blur_radius(inst, final_t);

        double scale_zoom = effective_zoom;
        if (scale_zoom < 0.001) scale_zoom = 0.001;
        const double inv_scale = 1.0 / scale_zoom;

        const double cx = w / 2.0;
        const double cy = h / 2.0;

        const double a = cos_t * inv_scale;
        const double b = -sin_t * inv_scale;
        const double c = sin_t * inv_scale;
        const double d = cos_t * inv_scale;

        const double tx = cx + shake_x - (cx * a + cy * b);
        const double ty = cy + shake_y - (cx * c + cy * d);

        int min_x = std::max(0, inst->content_min_x - padding);
        int min_y = std::max(0, inst->content_min_y - padding);
        int max_x = std::min(source_w - 1, inst->content_max_x + padding);
        int max_y = std::min(source_h - 1, inst->content_max_y + padding);

        // ---- RENDER: Two separate loops for clarity and speed ----
        if (blur_radius <= 0) {
            // --- FAST PATH: No blur (bilinear only) ---
            for (int y = 0; y < h; ++y) {
                const double base_x = b * (double)y + tx + padding;
                const double base_y = d * (double)y + ty + padding;
                for (int x = 0; x < w; ++x) {
                    double src_x = a * (double)x + base_x;
                    double src_y = c * (double)x + base_y;
                    uint8_t* out_ptr = (uint8_t*)&outframe[y * w + x];
                    content_clamped_smoothed_sample(source_buf, source_w, source_h,
                                                    min_x, min_y, max_x, max_y,
                                                    src_x, src_y, out_ptr);
                }
            }
        } else {
            // --- BLUR PATH: with fast star blur ---
            for (int y = 0; y < h; ++y) {
                const double base_x = b * (double)y + tx + padding;
                const double base_y = d * (double)y + ty + padding;
                for (int x = 0; x < w; ++x) {
                    double src_x = a * (double)x + base_x;
                    double src_y = c * (double)x + base_y;
                    uint8_t* out_ptr = (uint8_t*)&outframe[y * w + x];

                    // Check if outside content (early exit for black)
                    if (src_x < inst->content_min_x - 1.0 || src_x > inst->content_max_x + 1.0 ||
                        src_y < inst->content_min_y - 1.0 || src_y > inst->content_max_y + 1.0) {
                        out_ptr[0] = out_ptr[1] = out_ptr[2] = out_ptr[3] = 0;
                        continue;
                    }

                    int ix = (int)(src_x + 0.5);
                    int iy = (int)(src_y + 0.5);
                    ix = std::max(min_x, std::min(ix, max_x));
                    iy = std::max(min_y, std::min(iy, max_y));

                    fast_blur_sample(source_buf, source_w, source_h,
                                     min_x, min_y, max_x, max_y,
                                     ix, iy, blur_radius, out_ptr);
                }
            }
        }
        // Note: scratch_buffer is NOT deleted here – it persists for the next frame.
    }
}
