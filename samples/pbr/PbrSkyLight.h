#pragma once

// Sample-side SkyLight component. the reference drives the cloud SkyAO map from a
// SkyLightComponent (bCloudAmbientOcclusion plus the four component fields);
// this project has no component system, so this unit fills the renderer's
// SkyLightComponentParams from command-line options and hands the resolved
// settings to the SkyAO lane.
//
// Defaults follow the reference exactly (SkyLightComponent.cpp:341-345), which is why the
// pre-existing `--cloud-sky-ao-*` options and the new `--skylight-*` overrides
// produce the same map by default: the reference's defaults and the lane's defaults agree.

#include "whale/renderer/SkyLightComponent.h"

#include "PbrOptions.h"

namespace whale::pbr_sample {

// Builds the component from the options. `--skylight-*` flags override the
// the reference-default fields; every other field keeps the the reference default.
[[nodiscard]] renderer::SkyLightComponentParams make_sky_light_component(const Options& options);

} // namespace whale::pbr_sample
