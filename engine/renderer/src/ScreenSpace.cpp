// The screen-space render implementations. Everything moved, verbatim and unchanged,
// into the concern units beside this file: the passes in ScreenSpace{Ssao,Ssr,Composite}.cpp,
// their record_* members appended to those same units, the free trace/resolve/cone functions
// in ScreenSpace{Noise,Resolve,Trace,Cones}.cpp, and the helper namespaces in
// ScreenSpaceSupport.h. This file keeps the include block so the target still has one entry
// point.

// The screen-space render implementations. The three passes, the SSR temporal helpers
// and the shared helper namespaces moved, verbatim and unchanged, into the units beside
// it:
//   ScreenSpaceSsao.cpp (The SSAO pass)
//   ScreenSpaceSsr.cpp (The SSR pass plus its temporal helpers)
//   ScreenSpaceComposite.cpp (The composite pass)
//   ScreenSpaceSupport.h (the helper namespaces)
//
// The remaining free functions (depth linearization, tile classification, the
// linear and Hi-Z cone tracers) stay here; they are the next extraction.

#include "ScreenSpaceSupport.h"
#include "whale/renderer/ScreenSpace.h"

#include "whale/core/Log.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <fstream>
#include <limits>
#include <span>
#include <vector>

