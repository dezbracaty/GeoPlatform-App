// Built and executed by the pinned native-candidate wrapper. Test the same
// scalar helper used at the real support clipping point, without constructing
// Print/Layer objects or requiring a second implementation of the predicate.
#include "libslic3r/Support/SupportLayerOverlap.hpp"

#include <cmath>
#include <cstdio>
#include <limits>

namespace {
struct Case {
    const char* name;
    double support_z;
    double support_bottom;
    double object_z;
    double object_height;
    double bridging_height;
    bool expected;
};
}

int main()
{
    using Slic3r::SupportMaterialInternal::is_layers_overlap;
    const double infinity = std::numeric_limits<double>::infinity();
    const double bottom = 0.75; // 1.0 - 0.25, exactly representable.
    const double bottom_threshold = bottom + EPSILON;
    const double upper_threshold = 1.0 - EPSILON;
    const double bridge_threshold = 0.5 + EPSILON;
    const Case cases[] {
        // Actual 41165484365 Vnormal records: both architectures must classify
        // both object-bottom contacts consistently, retaining full double data.
        {"arm-support1-object2", 0.4000000000000001, 0.2,
            0.6000000000000001, 0.20000000000000007, 0., false},
        {"x86-support1-object2", 0.39999999999999997, 0.2,
            0.6, 0.19999999999999996, 0., false},
        {"arm-support2-object3", 0.6000000000000001, 0.4000000000000001,
            0.8, 0.19999999999999996, 0., false},
        {"x86-support2-object3", 0.6000000000000001, 0.39999999999999997,
            0.8, 0.20000000000000007, 0., false},

        {"bottom-contact-equal", bottom, 0.5, 1., 0.25, 0., false},
        {"bottom-one-ulp-below", std::nextafter(bottom, -infinity), 0.5, 1., 0.25, 0., false},
        {"bottom-one-ulp-above", std::nextafter(bottom, infinity), 0.5, 1., 0.25, 0., false},
        {"bottom-half-epsilon-above", bottom + 0.5 * EPSILON, 0.5, 1., 0.25, 0., false},
        {"bottom-epsilon-threshold-below", std::nextafter(bottom_threshold, -infinity), 0.5, 1., 0.25, 0., false},
        {"bottom-epsilon-threshold-equal", bottom_threshold, 0.5, 1., 0.25, 0., false},
        {"bottom-epsilon-threshold-above", std::nextafter(bottom_threshold, infinity), 0.5, 1., 0.25, 0., true},
        {"actual-object-interior", 0.875, 0.5, 1., 0.25, 0., true},
        {"below-object-layer", 0.5, 0.25, 1., 0.25, 0., false},

        // The original equal-top branch remains first and uses strict < EPSILON.
        {"top-contact-equal", 1., 0.9, 1., 0.25, 0., true},
        {"top-one-ulp-below", std::nextafter(1., -infinity), 0.9, 1., 0.25, 0., true},
        {"top-one-ulp-above", std::nextafter(1., infinity), 0.9, 1., 0.25, 0., true},
        {"top-tolerance-just-inside", std::nextafter(EPSILON, 0.), 0., 0., 0.25, 0., true},
        {"top-tolerance-exact", EPSILON, 0., 0., 0.25, 0., false},
        {"top-tolerance-just-outside", std::nextafter(EPSILON, infinity), 0., 0., 0.25, 0., false},

        // Upper support still checks its own bottom against object top - EPSILON.
        {"upper-bottom-penetrates", 1.25, 0.875, 1., 0.25, 0., true},
        {"upper-bottom-contact", 1.25, 1., 1., 0.25, 0., false},
        {"upper-bottom-within-epsilon", 1.25, 1. - 0.5 * EPSILON, 1., 0.25, 0., false},
        {"upper-bottom-threshold-below", 1.25, std::nextafter(upper_threshold, -infinity), 1., 0.25, 0., true},
        {"upper-bottom-threshold-equal", 1.25, upper_threshold, 1., 0.25, 0., false},
        {"upper-bottom-threshold-above", 1.25, std::nextafter(upper_threshold, infinity), 1., 0.25, 0., false},

        // Override precedence is unchanged: only bridge height > EPSILON is used.
        {"bridge-extends-effective-layer", 0.6, 0.25, 1., 0.25, 0.5, true},
        {"bridge-absent-does-not-extend", 0.6, 0.25, 1., 0.25, 0., false},
        {"bridge-fallback-zero", 0.875, 0.5, 1., 0.25, 0., true},
        {"bridge-fallback-negative", 0.875, 0.5, 1., 0.25, -0.1, true},
        {"bridge-fallback-below-epsilon", 0.875, 0.5, 1., 0.25, std::nextafter(EPSILON, 0.), true},
        {"bridge-fallback-at-epsilon", 0.875, 0.5, 1., 0.25, EPSILON, true},
        {"bridge-override-above-epsilon", 0.875, 0.5, 1., 0.25, std::nextafter(EPSILON, infinity), false},
        {"bridge-bottom-contact", 0.5, 0.25, 1., 0.25, 0.5, false},
        {"bridge-bottom-epsilon-threshold-below", std::nextafter(bridge_threshold, -infinity), 0.25, 1., 0.25, 0.5, false},
        {"bridge-bottom-epsilon-threshold-equal", bridge_threshold, 0.25, 1., 0.25, 0.5, false},
        {"bridge-bottom-epsilon-threshold-above", std::nextafter(bridge_threshold, infinity), 0.25, 1., 0.25, 0.5, true},
        {"bridge-does-not-change-equal-top-priority", 1., 0.9, 1., 0.25, 0.5, true},
        {"bridge-does-not-change-upper-branch", 1.25, 0.875, 1., 0.25, 0.5, true},
    };

    size_t failures = 0;
    for (const Case& test : cases) {
        const bool actual = is_layers_overlap(test.support_z, test.support_bottom,
            test.object_z, test.object_height, test.bridging_height);
        if (actual != test.expected) {
            ++failures;
            std::fprintf(stderr, "FAIL %s expected=%d actual=%d supportZ=%a bottomZ=%a objectZ=%a height=%a bridge=%a\n",
                test.name, int(test.expected), int(actual), test.support_z, test.support_bottom,
                test.object_z, test.object_height, test.bridging_height);
        }
    }
    const bool default_bridge = is_layers_overlap(0.875, 0.5, 1., 0.25);
    if (!default_bridge) {
        ++failures;
        std::fprintf(stderr, "FAIL omitted-bridge-argument must use ordinary object height\n");
    }
    constexpr size_t count = sizeof(cases) / sizeof(cases[0]) + 1;
    static_assert(count == 39, "The complete reviewed support overlap suite is required");
    const int printed = std::printf("OrcaSupportOverlapCheck: %zu cases, %zu failures\n", count, failures);
    const int flushed = std::fflush(stdout);
    if (printed < 0 || flushed != 0)
        return 1;
    return failures == 0 ? 0 : 1;
}
