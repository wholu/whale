// The courtyard screen-space readback suite. It used to hold 13 cases and three helper
// namespaces in one 3,896-line unit; both moved, verbatim and unchanged, into the
// concern-split units beside it:
//   test_screen_space_ssr_multiframe.cpp (Multi-frame and Hi-Z gate SSR readback)
//   test_screen_space_ssr_resolve.cpp (Resolve parity and odd-extent readback)
//   test_screen_space_ssr_temporal.cpp (Temporal readback and the post sample graph)
//   test_screen_space_courtyard_trace.cpp (Courtyard trace and cone readback)
//   test_screen_space_courtyard_temporal.cpp (Courtyard temporal and history readback)
//   test_screen_space_courtyard_shared.h (the helper namespaces)
//
// The include block stays here so the file still compiles and the suite has one entry
// point.

#include "whale/golden/Image.h"
#include "whale/math/Math.h"
#include "whale/renderer/ScreenSpace.h"
#include "gpu_test_context.h"
#include "test_framework.h"
#include "test_paths.h"
#include "test_screen_space_shared.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

using namespace whale;
using namespace screen_space_test;

// ---------------------------------------------------------------------------------------------
// Multi-frame GPU readback through a real SsrPass
// ---------------------------------------------------------------------------------------------
//
// These tests drive the cached FrameGraph once per frame with begin_frame()/end_frame() so the
// pass sees a real monotonically increasing Device::frame_index(). That is the only way to observe
// the temporal kRing rotation, the persistent-history handoff and the per-frame Hi-Z gate through
// the production descriptor sets and barriers instead of the standalone shader dispatch.

