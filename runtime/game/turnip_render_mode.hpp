#pragma once

// Turnip render pass mode policy (cp2077_runner.cpp, configure_driver). Pure so it can be checked on the PC:
// tests/test_turnip_mode/turnip_mode_test.cpp.
//
// Since 0.1.307 every Turnip run gets TU_DEBUG=sysmem: A8xx Turnip GMEM page-faults (DEVICE_LOST) in dense scenes on
// Adreno 830 and left dark objects on v27. GMEM only on request: marker cyport_turnip_gmem or the launcher A/B switch.

namespace cyport::game::turnip_mode {

enum class Mode { Untouched, ForceSysmem, DriverChooses };

// turnip: the driver is Mesa Turnip. tu_mode: TU_DEBUG already names gmem / sysmem (the user's choice wins).
// gmem_marker / ab_auto: GMEM requested. sysmem_marker: sysmem forced even when GMEM was requested.
constexpr Mode decide(bool turnip, bool tu_mode, bool gmem_marker, bool ab_auto, bool sysmem_marker) {
    if (!turnip || tu_mode) return Mode::Untouched;
    if ((gmem_marker || ab_auto) && !sysmem_marker) return Mode::DriverChooses;
    return Mode::ForceSysmem;
}

}  // namespace cyport::game::turnip_mode
