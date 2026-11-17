// The Strata geometry-page GPU test suite. Its 947-line helper namespace and its 14 cases
// moved, verbatim and unchanged, into the units beside it:
//   test_strata_pages_gpu_table.cpp (The page table after streaming, the flat-path equality and the ancestor fallback)
//   test_strata_pages_geometry.cpp (Geometry-page decode and the page-miss fallback)
//   test_strata_pages_gpu_deferred.cpp (The per-frame table publishing and the budget shrink)
//   test_strata_pages_gpu_parity.cpp (Deferred gbuffer parity against the flat path)
//   test_strata_pages_gpu_shared.h (the helper namespace)
//
// The include block stays here so the file still compiles and the suite keeps one entry
// point.

#include "strata/StrataCuller.h"
#include "strata/StrataPageDraw.h"
#include "strata/StrataPageTable.h"
#include "whale/asset/CookedTexture.h"
#include "whale/asset/VirtualTexture.h"
#include "whale/renderer/FrameGraph.h"
#include "whale/renderer/GBuffer.h"
#include "whale/renderer/Material.h"
#include "whale/renderer/Mesh.h"
#include "whale/renderer/VirtualTexture.h"
#include "test_framework.h"
#include "unit/rhi/gpu_test_context.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using namespace whale;
using namespace whale::renderer::strata;


#include "test_strata_pages_gpu_shared.h"
