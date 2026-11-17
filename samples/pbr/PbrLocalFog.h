#pragma once

#include "whale/renderer/LocalFogVolume.h"
#include "whale/renderer/VolumetricFog.h"

namespace whale::pbr_sample {

// Opt-in `--local-fog` demo: a small set of ground-mist volumes in front of the courtyard
// camera plus the per-frame helpers the sample needs to publish them. See
// docs/local-fog-volumes.md for the contract; the volumes stay behind the flag so the default
// image and the golden captures are unchanged.

// Authored volume set. The list is immutable; `local_fog_demo_volume_count()` reports it.
[[nodiscard]] std::span<const whale::renderer::local_fog::Volume> local_fog_demo_volumes();

// Builds the per-view tile/record set from the demo volumes and the frame camera. `camera_right`
// and `camera_up` must already be scaled by the projection (tan(fov/2) * aspect and tan(fov/2)),
// exactly as FogFrameParams carries them. Returns the record count, or 0 when nothing survives.
[[nodiscard]] whale::u32 update_local_fog_view(const whale::renderer::local_fog::Volume* volumes,
                                            whale::usize count,
                                            const whale::renderer::local_fog::ViewCamera& camera,
                                            whale::u32 viewport_width, whale::u32 viewport_height,
                                            whale::renderer::local_fog::View& out);

} // namespace whale::pbr_sample
