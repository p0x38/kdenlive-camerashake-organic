#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <new>

extern "C" {
#include <frei0r.h>

struct FrameRateLimiterInstance {
    unsigned int width = 0;
    unsigned int height = 0;

    std::size_t frame_size = 0;
    std::size_t frame_bytes = 0;

    // Frei0r parameters, normalized to [0, 1].
    // 0: target FPS (1-60)
    // 1: phase (0-100%)
    double params[2] = {
        12.0 / 60.0,
        0.0
    };

    // Cached input frame.
    uint32_t* cached_frame = nullptr;

    double last_bucket = 0.0;
    double last_time = 0.0;

    bool has_frame = false;
};

int f0r_init(void) {
    return 1;
}

void f0r_deinit(void) {
}

void f0r_get_plugin_info(f0r_plugin_info_t* info) {
    if (info == nullptr)
        return;

    info->name = "Frame Rate Limiter";
    info->author = "p0x38";
    info->plugin_type = F0R_PLUGIN_TYPE_FILTER;
    info->color_model = F0R_COLOR_MODEL_RGBA8888;
    info->frei0r_version = FREI0R_MAJOR_VERSION;
    info->major_version = 1;
    info->minor_version = 0;
    info->num_params = 2;
    info->explanation =
        "Reduces the effective frame rate by holding sampled frames.";
}

void f0r_get_param_info(f0r_param_info_t* info, int param_index) {
    if (info == nullptr || param_index < 0 || param_index >= 2)
        return;

    static const char* names[] = {
        "target_fps",
        "phase"
    };

    info->name = names[param_index];
    info->type = F0R_PARAM_DOUBLE;
    info->explanation = nullptr;
}

f0r_instance_t f0r_construct(
    unsigned int width,
    unsigned int height
) {
    if (width == 0 || height == 0)
        return nullptr;

    const std::size_t w = width;
    const std::size_t h = height;

    constexpr std::size_t max_size =
        std::numeric_limits<std::size_t>::max();

    if (w > max_size / h)
        return nullptr;

    const std::size_t pixel_count = w * h;

    if (pixel_count > max_size / sizeof(uint32_t))
        return nullptr;

    auto* inst = new (std::nothrow) FrameRateLimiterInstance{};

    if (inst == nullptr)
        return nullptr;

    inst->cached_frame =
        new (std::nothrow) uint32_t[pixel_count];

    if (inst->cached_frame == nullptr) {
        delete inst;
        return nullptr;
    }

    inst->width = width;
    inst->height = height;
    inst->frame_size = pixel_count;
    inst->frame_bytes = pixel_count * sizeof(uint32_t);

    return inst;
}

void f0r_destruct(f0r_instance_t instance) {
    if (instance == nullptr)
        return;

    auto* inst = static_cast<FrameRateLimiterInstance*>(instance);

    delete[] inst->cached_frame;
    delete inst;
}

void f0r_set_param_value(
    f0r_instance_t instance,
    f0r_param_t param,
    int param_index
) {
    if (instance == nullptr ||
        param == nullptr ||
        param_index < 0 ||
        param_index >= 2) {
        return;
    }

    auto* inst = static_cast<FrameRateLimiterInstance*>(instance);

    const double value =
        *static_cast<const double*>(param);

    if (!std::isfinite(value))
        return;

    inst->params[param_index] =
        std::clamp(value, 0.0, 1.0);

    // Parameter changes invalidate the cached sampling state.
    inst->has_frame = false;
}

void f0r_get_param_value(
    f0r_instance_t instance,
    f0r_param_t param,
    int param_index
) {
    if (instance == nullptr ||
        param == nullptr ||
        param_index < 0 ||
        param_index >= 2) {
        return;
    }

    const auto* inst =
        static_cast<const FrameRateLimiterInstance*>(instance);

    *static_cast<double*>(param) = inst->params[param_index];
}

void f0r_update(
    f0r_instance_t instance,
    double time,
    const uint32_t* inframe,
    uint32_t* outframe
) {
    if (instance == nullptr ||
        inframe == nullptr ||
        outframe == nullptr) {
        return;
    }

    auto* inst = static_cast<FrameRateLimiterInstance*>(instance);

    // Handle invalid timestamps by passing the input through.
    if (!std::isfinite(time)) {
        inst->has_frame = false;

        std::memmove(
            outframe,
            inframe,
            inst->frame_bytes
        );

        return;
    }

    // Convert normalized parameters to user-facing values.
    const double target_fps =
        std::clamp(inst->params[0], 1.0 / 60.0, 1.0) * 60.0;

    const double phase =
        std::clamp(inst->params[1], 0.0, 1.0);

    // Each interval represents one output sample.
    const double bucket =
        std::floor(time * target_fps + phase);

    if (!std::isfinite(bucket)) {
        inst->has_frame = false;

        std::memmove(
            outframe,
            inframe,
            inst->frame_bytes
        );

        return;
    }

    // A backwards timestamp indicates a seek or reverse playback.
    const bool seeked_backwards =
        inst->has_frame && time < inst->last_time;

    const bool new_interval =
        !inst->has_frame || bucket != inst->last_bucket;

    // Sample the current input frame when entering a new interval.
    if (new_interval || seeked_backwards) {
        std::memmove(
            inst->cached_frame,
            inframe,
            inst->frame_bytes
        );

        inst->last_bucket = bucket;
        inst->has_frame = true;
    }

    inst->last_time = time;

    // Hold the previously sampled frame.
    std::memmove(
        outframe,
        inst->cached_frame,
        inst->frame_bytes
    );
}

}