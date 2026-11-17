// The Glint render implementation. The helper namespaces and the volume, CPU reference,
// clamp and pass members moved, verbatim and unchanged, into the units beside it:
//   GlintVolume.cpp (The volume accessors and the world-scale selection/budget helpers)
//   GlintCpuReference.cpp (The CPU reference: relocation, probes, Hi-Z and tracing)
//   GlintClamps.cpp (The parameter clamps and the ambient blend)
//   GlintPassImpl.cpp (The GPU pass: create, configure, update_frame, records, graph)
//   GlintSupport.h (the helper namespaces)
//
// The include block stays here so the file still compiles and the target keeps one
// entry point.

#include "whale/renderer/Glint.h"

#include "whale/core/Log.h"
#include "whale/renderer/LightDirection.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <string>


