// The animation-graph document implementation. The helper namespace and the document,
// validation, JSON, compile and preview members moved, verbatim and unchanged, into the
// units beside it:
//   AnimGraphDocumentStructure.cpp (The document's node and connection bookkeeping)
//   AnimGraphDocumentValidate.cpp (Graph validation and diagnostics)
//   AnimGraphDocumentJson.cpp (The JSON round-trip and the file save/load wrappers)
//   AnimGraphCompile.cpp (The compiled graph, its bind/evaluate and the graph compiler)
//   AnimGraphPreview.cpp (The preview model: source loading, compile and stepping)
//   AnimGraphDocumentSupport.h (the helper namespace and the name tables)
//
// The include block stays here so the file still compiles and the target keeps one
// entry point.

#include "whale/editor/AnimGraphDocument.h"

#include "whale/animation/Sampler.h"
#include "whale/asset/Gltf.h"
#include "whale/core/AtomicFile.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <iterator>
#include <span>
#include <system_error>
#include <unordered_map>
#include <unordered_set>


#include "AnimGraphDocumentSupport.h"

namespace whale::editor {

} // namespace whale::editor
