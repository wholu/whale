// The automation session implementation. It used to hold the helper namespace and all 39
// member definitions in one 3,074-line unit; both moved, verbatim and unchanged, into the
// concern-split units beside it:
//   AutomationSessionIo.cpp (Session lifecycle, path resolution and the write gate)
//   AutomationSessionJson.cpp (Snapshot diffs, component reads and component writes)
//   AutomationSessionEntities.cpp (Entity, selection, material, light, save and undo writes)
//   AutomationSessionPie.cpp (PIE control, state and capture)
//   AutomationSessionDispatch.cpp (The shared dispatch helper and the read/write method tables)
//   AutomationSessionSupport.h (the anonymous-namespace helpers)
//
// The include block stays here so the file still compiles and the target keeps one
// entry point.

#include "whale/automation/AutomationSession.h"

#include "whale/automation/LightComponent.h"
#include "whale/core/Log.h"
#include "whale/editor/EditorComponents.h"
#include "whale/editor/PlaySession.h"
#include "whale/editor/SceneEdit.h"
#include "whale/scene/Components.h"
#include "whale/scene/RenderPacket.h"
#include "whale/scene/SceneSerialization.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <set>
#include <span>
#include <system_error>
#include <utility>

