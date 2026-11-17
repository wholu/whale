// The Strata software-raster GPU test suite. This unit used to hold all 43 cases;
// they moved, verbatim and unchanged, into the concern-split units beside it:
//   test_strata_sw_gpu_visibility.cpp (8 cases)
//   test_strata_sw_gpu_gbuffer.cpp (8 cases)
//   test_strata_sw_gpu_skinning.cpp (10 cases)
//   test_strata_sw_gpu_pages.cpp (4 cases)
//   test_strata_sw_gpu_parity_a.cpp (3 cases)
//   test_strata_sw_gpu_parity_b.cpp (3 cases)
//   test_strata_sw_gpu_parity_c.cpp (3 cases)
//   test_strata_sw_gpu_capture.cpp (4 cases)
//
// The include block stays here so the file still compiles and so the suite has a
// single entry point; the shared helpers live in test_strata_sw_shared.h.

#include "whale/asset/Strata.h"
#include "whale/renderer/GBuffer.h"
#include "whale/renderer/PbrMath.h"
#include "strata/StrataSwPass.h"
#include "strata/StrataSwRaster.h"
#include "test_framework.h"
#include "unit/rhi/gpu_test_context.h"
#include "unit/renderer/test_strata_sw_shared.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <vector>

using namespace whale;
using namespace whale::renderer::strata;
