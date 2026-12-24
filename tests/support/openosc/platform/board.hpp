#pragma once
#include <cstdint>
// Host-only seam: the actual boot gate and image validator are compiled. Only
// peripheral service, LTDC state and the final machine jump are replaced.
struct HostLtdc { uint32_t GCR = 0; };
extern HostLtdc *LTDC;
inline constexpr uint32_t LTDC_GCR_LTDCEN = 1;
bool hostLtdcClockEnabled();
#define __HAL_RCC_LTDC_IS_CLK_ENABLED() hostLtdcClockEnabled()
namespace openosc { class Board { public: static void service(); }; }
