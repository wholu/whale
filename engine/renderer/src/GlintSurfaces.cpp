// The Glint surface cache implementation. The CPU helper namespaces, the residency tracker
// and the GPU cache pass moved, verbatim and unchanged, into the units beside it:
//   GlintSurfaceResidency.cpp
//   GlintSurfaceCache.cpp
//   GlintSurfacesSupport.h (the helper namespaces)
//
// The include block stays here so the file still compiles and the target keeps one entry
// point.

#include "whale/renderer/GlintSurfaces.h"

#include "whale/core/Log.h"
#include "whale/renderer/LightDirection.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>
#include <string>


#include "GlintSurfacesSupport.h"

namespace whale::renderer {
namespace {
} // namespace

const char* glint_surface_debug_name(GlintSurfaceDebugView view) {
    switch (view) {
    case GlintSurfaceDebugView::Cards:
        return "cards";
    case GlintSurfaceDebugView::Pages:
        return "pages";
    case GlintSurfaceDebugView::Radiosity:
        return "radiosity";
    case GlintSurfaceDebugView::Reflections:
        return "reflection";
    case GlintSurfaceDebugView::Denoise:
        return "denoise";
    default:
        return "off";
    }
}

bool parse_glint_surface_debug(const char* text, GlintSurfaceDebugView& view) {
    if (text == nullptr) {
        return false;
    }
    const std::string value(text);
    if (value == "off" || value == "0") {
        view = GlintSurfaceDebugView::Off;
    } else if (value == "cards" || value == "card" || value == "1") {
        view = GlintSurfaceDebugView::Cards;
    } else if (value == "pages" || value == "page" || value == "2") {
        view = GlintSurfaceDebugView::Pages;
    } else if (value == "radiosity" || value == "bounce" || value == "3") {
        view = GlintSurfaceDebugView::Radiosity;
    } else if (value == "reflection" || value == "reflections" || value == "4") {
        view = GlintSurfaceDebugView::Reflections;
    } else if (value == "denoise" || value == "confidence" || value == "5") {
        view = GlintSurfaceDebugView::Denoise;
    } else {
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------------------------
// Configuration and memory
// ---------------------------------------------------------------------------------------------

bool GlintSurfaceConfig::valid() const {
    return atlas_pages >= kGlintSurfaceMinAtlasPages && atlas_pages <= kGlintSurfaceMaxAtlasPages &&
           capture_budget >= 1 && capture_budget <= 256 && radiosity_budget >= 1 &&
           radiosity_budget <= 256 &&
           (probe_spacing == 4 || probe_spacing == 8 || probe_spacing == 16) &&
           probe_rays == kGlintSurfaceProbeRays && radiosity_alpha >= 0.0f &&
           radiosity_alpha <= 1.0f && max_ray_radiance > 0.0f &&
           reflection_max_roughness >= 0.0f && reflection_max_roughness <= 1.0f &&
           reflection_intensity >= 0.0f && reflection_intensity <= 4.0f &&
           diffuse_weight >= 0.0f && diffuse_weight <= 1.0f &&
           history >= 0.0f && history <= kGlintSurfaceMaxHistory && history_reset >= 0.0f &&
           history_reset <= 1.0f && denoise_radius <= 2u &&
           // The bounce-2 gain shares the diffuse weight's rule: a finite value in [0, 1]. A NaN
           // or an out-of-range gain is rejected here rather than silently clamped in the shader.
           bounce2_gain >= 0.0f && bounce2_gain <= kGlintBounce2MaxGain &&
           // Near-field gather: the radius and strength are finite and in range, or the config is
           // refused here instead of being clamped behind the caller's back.
           near_field_radius >= kGlintNearFieldMinRadius &&
           near_field_radius <= kGlintNearFieldMaxRadius && near_field_strength >= 0.0f &&
           near_field_strength <= 1.0f;
}

u32 GlintSurfaceConfig::parent_page_count(u32 card_count) const {
    return (card_count + kGlintSurfaceParentSlots - 1) / kGlintSurfaceParentSlots;
}

u64 GlintSurfaceConfig::surface_bytes(u32 card_count) const {
    const u64 pages = total_page_count(card_count);
    return pages * static_cast<u64>(kGlintSurfacePageSize) * kGlintSurfacePageSize *
           kGlintSurfaceTexelBytes;
}

u64 GlintSurfaceConfig::indirect_bytes() const {
    return static_cast<u64>(hi_page_count()) * kGlintSurfaceIndirectSize * kGlintSurfaceIndirectSize *
           kGlintSurfaceIndirectWords * 4u;
}

u64 GlintSurfaceConfig::probe_bytes(u32 card_count) const {
    const u32 probes_per_axis = kGlintSurfacePageSize / probe_spacing;
    return static_cast<u64>(card_count) * probes_per_axis * probes_per_axis *
           kGlintSurfaceProbeWords * 4u;
}

u64 GlintSurfaceConfig::table_bytes(u32 card_count) const {
    return static_cast<u64>(card_count) *
           (sizeof(GlintGpuSurfaceCard) + sizeof(GlintGpuSurfacePage));
}

u64 GlintSurfaceConfig::total_bytes(u32 card_count) const {
    return surface_bytes(card_count) + indirect_bytes() + probe_bytes(card_count) +
           table_bytes(card_count);
}

// ---------------------------------------------------------------------------------------------
// Cards
// ---------------------------------------------------------------------------------------------

GlintSurfaceCard glint_card_from_asset(const asset::GlintCard& card) {
    GlintSurfaceCard result;
    result.facing = card.facing;
    result.instance_count = card.instance_count;
    result.center = card.center;
    result.depth = card.depth;
    result.axis_u = card.axis_u;
    result.extent_u = card.extent_u;
    result.axis_v = card.axis_v;
    result.extent_v = card.extent_v;
    result.bounds_min = card.bounds_min;
    result.bounds_max = card.bounds_max;
    result.area = card.area;
    return result;
}

std::vector<GlintSurfaceCard> glint_cards_from_boxes(std::span<const GlintBox> boxes,
                                                    f32 min_face_area) {
    std::vector<GlintSurfaceCard> cards;
    for (const GlintBox& box : boxes) {
        for (u32 facing = 0; facing < asset::kGlintCardsDirections; ++facing) {
            Vec3 axis_u;
            Vec3 axis_v;
            Vec3 normal;
            asset::glint_card_basis(facing, axis_u, axis_v, normal);
            const u32 axis = facing >> 1u;
            const bool positive = (facing & 1u) == 0u;
            const auto component = [](const Vec3& value, u32 index) {
                return index == 0 ? value.x : (index == 1 ? value.y : value.z);
            };
            const auto set_component = [](Vec3& value, u32 index, f32 element) {
                if (index == 0) {
                    value.x = element;
                } else if (index == 1) {
                    value.y = element;
                } else {
                    value.z = element;
                }
            };
            const f32 plane = positive ? component(box.max, axis) : component(box.min, axis);
            const f32 back = positive ? component(box.min, axis) : component(box.max, axis);
            const u32 u_axis = (axis + 1u) % 3u;
            const u32 v_axis = (axis + 2u) % 3u;
            const f32 u_min = component(box.min, u_axis);
            const f32 u_max = component(box.max, u_axis);
            const f32 v_min = component(box.min, v_axis);
            const f32 v_max = component(box.max, v_axis);
            const f32 area = (u_max - u_min) * (v_max - v_min);
            if (area < min_face_area) {
                continue;
            }
            GlintSurfaceCard card;
            card.facing = facing;
            card.instance_count = 1;
            card.center = Vec3{};
            set_component(card.center, axis, plane);
            set_component(card.center, u_axis, (u_min + u_max) * 0.5f);
            set_component(card.center, v_axis, (v_min + v_max) * 0.5f);
            card.depth = std::max(std::fabs(plane - back), 1.0e-4f);
            card.axis_u = axis_u;
            card.extent_u = u_max - u_min;
            card.axis_v = axis_v;
            card.extent_v = v_max - v_min;
            card.bounds_min = box.min;
            card.bounds_max = box.max;
            card.area = area;
            cards.push_back(card);
        }
    }
    std::sort(cards.begin(), cards.end(), [](const GlintSurfaceCard& a, const GlintSurfaceCard& b) {
        if (a.facing != b.facing) {
            return a.facing < b.facing;
        }
        if (a.center.x != b.center.x) {
            return a.center.x < b.center.x;
        }
        if (a.center.y != b.center.y) {
            return a.center.y < b.center.y;
        }
        if (a.center.z != b.center.z) {
            return a.center.z < b.center.z;
        }
        return a.extent_u < b.extent_u;
    });
    return cards;
}

std::vector<u32> glint_surface_cards_overlapping(std::span<const GlintSurfaceCard> cards,
                                                 const GlintBox& box) {
    // Conservative AABB overlap, boundary inclusive: a capture covers its source box's extents, so
    // card-vs-box reduces to box-vs-box on every axis. A box resting exactly on another's face
    // therefore pulls the resting box's cards in as well - documented behaviour of update_boxes().
    std::vector<u32> result;
    for (u32 card = 0; card < cards.size(); ++card) {
        const GlintSurfaceCard& candidate = cards[card];
        const bool overlaps =
            candidate.bounds_min.x <= box.max.x && box.min.x <= candidate.bounds_max.x &&
            candidate.bounds_min.y <= box.max.y && box.min.y <= candidate.bounds_max.y &&
            candidate.bounds_min.z <= box.max.z && box.min.z <= candidate.bounds_max.z;
        if (overlaps) {
            result.push_back(card);
        }
    }
    return result;
}

Vec3 glint_card_normal(const GlintSurfaceCard& card) { return cross(card.axis_u, card.axis_v); }

Vec3 glint_card_position(const GlintSurfaceCard& card, Vec2 uv, f32 depth) {
    const Vec3 normal = glint_card_normal(card);
    return card.center + card.axis_u * ((uv.x - 0.5f) * card.extent_u) +
           card.axis_v * ((uv.y - 0.5f) * card.extent_v) - normal * (depth * card.depth);
}

bool glint_card_uv(const GlintSurfaceCard& card, const Vec3& world, Vec2& out_uv,
                   f32& out_depth) {
    const Vec3 local = world - card.center;
    const f32 u = card.extent_u > 1.0e-6f
                      ? dot(local, card.axis_u) / card.extent_u + 0.5f
                      : 0.5f;
    const f32 v = card.extent_v > 1.0e-6f
                      ? dot(local, card.axis_v) / card.extent_v + 0.5f
                      : 0.5f;
    const Vec3 normal = glint_card_normal(card);
    const f32 depth = card.depth > 1.0e-6f ? -dot(local, normal) / card.depth : 0.0f;
    out_uv = {u, v};
    out_depth = depth;
    return u >= -1.0e-4f && u <= 1.0f + 1.0e-4f && v >= -1.0e-4f && v <= 1.0f + 1.0e-4f &&
           depth >= -1.0e-3f && depth <= 1.0f + 1.0e-3f;
}

Vec2 glint_surface_texel_uv(Vec2 uv, u32 texels) {
    const f32 size = static_cast<f32>(std::max(texels, 1u));
    const f32 x = std::clamp(uv.x * size - 0.5f, 0.0f, size - 1.0f);
    const f32 y = std::clamp(uv.y * size - 0.5f, 0.0f, size - 1.0f);
    return {(x + 0.5f) / size, (y + 0.5f) / size};
}

u32 glint_surface_page_index(u32 x, u32 y, u32 pages_per_axis) {
    return y * pages_per_axis + x;
}

bool glint_surface_page_coord(u32 index, u32 pages_per_axis, u32& x, u32& y) {
    if (pages_per_axis == 0 || index >= pages_per_axis * pages_per_axis) {
        return false;
    }
    x = index % pages_per_axis;
    y = index / pages_per_axis;
    return true;
}

Vec2 glint_surface_parent_slot_uv(u32 card_index) {
    const u32 slot = card_index % kGlintSurfaceParentSlots;
    return {static_cast<f32>((slot % kGlintSurfaceParentSlotsPerAxis) *
                             kGlintSurfaceParentSlotSize) /
                static_cast<f32>(kGlintSurfacePageSize),
            static_cast<f32>((slot / kGlintSurfaceParentSlotsPerAxis) *
                             kGlintSurfaceParentSlotSize) /
                static_cast<f32>(kGlintSurfacePageSize)};
}

GlintSurfacePage glint_make_page(const GlintSurfaceConfig& config, u32 card_index,
                                 u32 physical_page, u32 frame_index) {
    GlintSurfacePage page;
    page.card = card_index;
    page.last_used_frame = frame_index;
    page.parent_slot = card_index % kGlintSurfaceParentSlots;
    page.parent_page = config.hi_page_count() + card_index / kGlintSurfaceParentSlots;
    const u32 slot_x = (page.parent_slot % kGlintSurfaceParentSlotsPerAxis) *
                       kGlintSurfaceParentSlotSize;
    const u32 slot_y = (page.parent_slot / kGlintSurfaceParentSlotsPerAxis) *
                       kGlintSurfaceParentSlotSize;
    page.parent_x = slot_x;
    page.parent_y = slot_y;
    if (physical_page != kGlintSurfaceInvalidPage && physical_page < config.hi_page_count()) {
        page.physical_page = physical_page;
        page.physical_x = physical_page % config.atlas_pages;
        page.physical_y = physical_page / config.atlas_pages;
        page.level = 0;
        page.flags = 1u;
    } else {
        page.level = 1;
        page.flags = 1u | 2u;
    }
    return page;
}

std::vector<GlintSurfacePage> glint_build_page_table(const GlintSurfaceConfig& config,
                                                     std::span<const u32> physical_pages,
                                                     u32 frame_index) {
    std::vector<GlintSurfacePage> pages;
    pages.reserve(physical_pages.size());
    for (u32 card = 0; card < physical_pages.size(); ++card) {
        pages.push_back(glint_make_page(config, card, physical_pages[card], frame_index));
    }
    return pages;
}

GlintSurfaceSampleAddress glint_page_address(const GlintSurfacePage& page) {
    GlintSurfaceSampleAddress address;
    address.card = page.card;
    if (page.level == 0 && page.physical_page != kGlintSurfaceInvalidPage) {
        address.page = page.physical_page;
        address.x = page.physical_x;
        address.y = page.physical_y;
        address.texels = kGlintSurfacePageSize;
        address.parent = false;
    } else {
        address.page = page.parent_page;
        address.x = page.parent_x;
        address.y = page.parent_y;
        address.texels = kGlintSurfaceParentSlotSize;
        address.parent = true;
    }
    return address;
}

// ---------------------------------------------------------------------------------------------
// Allocation and residency
// ---------------------------------------------------------------------------------------------

GlintSurfaceAllocator::GlintSurfaceAllocator(u32 pages_per_axis) { reset(pages_per_axis); }

void GlintSurfaceAllocator::reset(u32 pages_per_axis) {
    pages_per_axis_ = std::max(pages_per_axis, 1u);
    cursor_ = 0;
    used_count_ = 0;
    used_.assign(static_cast<usize>(pages_per_axis_) * pages_per_axis_, 0u);
}

u32 GlintSurfaceAllocator::allocate() {
    if (used_count_ >= capacity()) {
        return kGlintSurfaceInvalidPage;
    }
    for (u32 attempt = 0; attempt < capacity(); ++attempt) {
        const u32 page = cursor_;
        cursor_ = (cursor_ + 1u) % capacity();
        if (used_[page] == 0u) {
            used_[page] = 1u;
            ++used_count_;
            return page;
        }
    }
    return kGlintSurfaceInvalidPage;
}

void GlintSurfaceAllocator::free(u32 page) {
    if (page >= capacity() || used_[page] == 0u) {
        return;
    }
    used_[page] = 0u;
    --used_count_;
}

bool GlintSurfaceAllocator::used(u32 page) const {
    return page < capacity() && used_[page] != 0u;
}

u32 GlintSurfaceAllocator::used_count() const { return used_count_; }

std::vector<GlintSurfaceFeedback> glint_compact_feedback(
    std::span<const GlintSurfaceFeedback> records, u32 max_unique, u32 minimum_hits) {
    std::vector<GlintSurfaceFeedback> best(kGlintSurfaceMaxCards);
    std::vector<u8> present(kGlintSurfaceMaxCards, 0u);
    for (const GlintSurfaceFeedback& record : records) {
        if (record.card >= kGlintSurfaceMaxCards || record.hits < minimum_hits) {
            continue;
        }
        GlintSurfaceFeedback& target = best[record.card];
        if (present[record.card] == 0u || record.hits > target.hits ||
            (record.hits == target.hits && record.level > target.level)) {
            target = record;
            present[record.card] = 1u;
        }
    }
    std::vector<GlintSurfaceFeedback> compacted;
    for (u32 card = 0; card < kGlintSurfaceMaxCards; ++card) {
        if (present[card] != 0u) {
            compacted.push_back(best[card]);
        }
    }
    std::sort(compacted.begin(), compacted.end(),
              [](const GlintSurfaceFeedback& a, const GlintSurfaceFeedback& b) {
                  if (a.hits != b.hits) {
                      return a.hits > b.hits;
                  }
                  return a.card < b.card;
              });
    if (compacted.size() > max_unique) {
        compacted.resize(max_unique);
    }
    std::sort(compacted.begin(), compacted.end(),
              [](const GlintSurfaceFeedback& a, const GlintSurfaceFeedback& b) {
                  return a.card < b.card;
              });
    return compacted;
}


void GlintSurfaceResidency::mark_captured(std::span<const u32> cards, u32 frame_index) {
    for (const u32 card : cards) {
        mark_captured(card, frame_index);
    }
}

void GlintSurfaceResidency::mark_captured(u32 card, u32 frame_index) {
    if (card < captured_frame_.size()) {
        captured_frame_[card] = frame_index;
    }
}

bool GlintSurfaceResidency::capture_pending(u32 card) const {
    return card < captured_frame_.size() &&
           captured_frame_[card] == std::numeric_limits<u32>::max();
}

// ---------------------------------------------------------------------------------------------
// CPU capture, lighting, radiosity
// ---------------------------------------------------------------------------------------------

GlintSurfaceCpuPage glint_capture_card_cpu(const GlintSurfaceCard& card,
                                           std::span<const GlintBox> boxes) {
    GlintSurfaceCpuPage page;
    page.card = 0;
    page.size = kGlintSurfacePageSize;
    page.texels.assign(static_cast<usize>(page.size) * page.size, GlintSurfaceTexel{});
    const Vec3 normal = glint_card_normal(card);
    for (u32 y = 0; y < page.size; ++y) {
        for (u32 x = 0; x < page.size; ++x) {
            const Vec2 uv{(static_cast<f32>(x) + 0.5f) / static_cast<f32>(page.size),
                          (static_cast<f32>(y) + 0.5f) / static_cast<f32>(page.size)};
            const Vec3 position = glint_card_position(card, uv, 0.0f);
            const Vec3 origin = position + normal * 0.02f;
            f32 nearest = card.depth + 0.05f;
            Vec3 hit_normal;
            const GlintBox* hit = nullptr;
            for (const GlintBox& box : boxes) {
                f32 distance = 0.0f;
                Vec3 box_normal;
                if (glint_box_intersect(box, origin, -normal, nearest, distance, box_normal) &&
                    distance < nearest) {
                    nearest = distance;
                    hit_normal = box_normal;
                    hit = &box;
                }
            }
            GlintSurfaceTexel& texel = page.texels[static_cast<usize>(y) * page.size + x];
            if (hit == nullptr) {
                texel.depth = 1.0f;
                texel.valid = false;
                continue;
            }
            texel.valid = true;
            texel.albedo = hit->albedo;
            texel.normal = hit_normal;
            texel.emissive = Vec3{hit->emissive, hit->emissive, hit->emissive};
            texel.depth = std::clamp((nearest - 0.02f) / std::max(card.depth, 1.0e-4f), 0.0f, 1.0f);
        }
    }
    return page;
}

void glint_light_card_cpu(const GlintSurfaceCard& card, std::span<const GlintBox> boxes,
                          const GlintSun& sun, GlintSurfaceCpuPage& page) {
    const Vec3 normal = glint_card_normal(card);
    const Vec3 sun_direction = safe_light_direction(sun.direction);
    const f32 no_l = std::max(dot(normal, sun_direction), 0.0f);
    for (u32 y = 0; y < page.size; ++y) {
        for (u32 x = 0; x < page.size; ++x) {
            GlintSurfaceTexel& texel = page.texels[static_cast<usize>(y) * page.size + x];
            if (!texel.valid) {
                continue;
            }
            const Vec2 uv{(static_cast<f32>(x) + 0.5f) / static_cast<f32>(page.size),
                          (static_cast<f32>(y) + 0.5f) / static_cast<f32>(page.size)};
            const Vec3 position = glint_card_position(card, uv, 0.0f);
            const bool shadowed =
                no_l > 0.0f &&
                glint_occluded(boxes, position + normal * 0.02f, sun_direction, 200.0f);
            texel.direct = shadowed ? Vec3::zero() : sun.color * no_l;
        }
    }
}

Vec3 GlintSurfaceRadianceField::sample(const Vec3& position, const Vec3& normal) const {
    if (!volume.valid() || irradiance.empty() || moments.empty()) {
        return ambient;
    }
    const f32 stochastic_random = stochastic ? std::clamp(random, 0.0f, 1.0f) : -1.0f;
    const GlintFieldSample sample = glint_sample_field_cpu(volume, position, normal, irradiance,
                                                           moments, offsets, validity, stale,
                                                           stochastic_random);
    if (sample.coverage <= 1.0e-4f || sample.weight <= 1.0e-4f) {
        return ambient;
    }
    return sample.irradiance * sample.coverage + ambient * (1.0f - sample.coverage);
}

f32 glint_cell_tag_cpu(u32 x, u32 y, u32 z) {
    u32 hash = x * 73856093u ^ y * 19349663u ^ z * 83492791u;
    hash ^= hash >> 13u;
    hash *= 0x85EBCA6Bu;
    hash ^= hash >> 16u;
    return static_cast<f32>(hash & 0x7FFFFFu) + 1.0f;
}

bool glint_surface_stale_from_probe_state(const GlintVolume& volume, const u32 anchors[3],
                                          std::span<const GlintGpuProbeState> states,
                                          std::span<u8> out_stale) {
    const u32 count = volume.probe_count();
    if (!volume.valid() || states.size() < count || out_stale.size() < count) {
        return false;
    }
    if (!volume.world) {
        std::fill(out_stale.begin(), out_stale.begin() + count, 0u);
        return true;
    }
    const u32 dims[3] = {volume.dims[0], volume.dims[1], volume.dims[2]};
    const u32 rotation[3] = {anchors[0] % dims[0], anchors[1] % dims[1], anchors[2] % dims[2]};
    for (u32 z = 0; z < dims[2]; ++z) {
        for (u32 y = 0; y < dims[1]; ++y) {
            for (u32 x = 0; x < dims[0]; ++x) {
                const u32 slot[3] = {(x + rotation[0]) % dims[0], (y + rotation[1]) % dims[1],
                                     (z + rotation[2]) % dims[2]};
                const u32 slot_probe = volume.index(slot[0], slot[1], slot[2]);
                const f32 resident = states[slot_probe].normal[3];
                const f32 current = glint_cell_tag_cpu(anchors[0] + x, anchors[1] + y,
                                                       anchors[2] + z);
                out_stale[volume.index(x, y, z)] =
                    std::isfinite(resident) && resident == current ? 0u : 1u;
            }
        }
    }
    return true;
}

GlintSurfaceRadianceField glint_surface_radiance_field_from_state(
    const GlintVolume& volume, const u32 anchors[3], std::span<const Vec3> irradiance,
    std::span<const Vec2> moments, std::span<const Vec3> offsets,
    std::span<const u8> validity, std::span<const GlintGpuProbeState> states,
    std::span<u8> stale_storage, Vec3 ambient) {
    if (!glint_surface_stale_from_probe_state(volume, anchors, states, stale_storage)) {
        GlintSurfaceRadianceField empty;
        empty.ambient = ambient; // An invalid field must still fall back to the caller's ambient.
        return empty;
    }
    GlintSurfaceRadianceField field;
    field.volume = volume;
    field.irradiance = irradiance;
    field.moments = moments;
    field.offsets = offsets;
    field.validity = validity;
    field.stale = stale_storage.first(volume.probe_count());
    field.ambient = ambient;
    return field;
}

Vec3 glint_sh_irradiance(std::array<Vec3, 4> coefficients, const Vec3& normal,
                         const Vec3& axis_u, const Vec3& axis_v) {
    const Vec3 n = normalize(normal);
    const Vec3 card_normal = cross(axis_u, axis_v);
    const f32 x = dot(n, axis_u);
    const f32 y = dot(n, axis_v);
    const f32 z = dot(n, card_normal);
    const f32 y00 = 0.282095f;
    const f32 c1 = 0.488603f;
    Vec3 result = coefficients[0] * (kPi * y00);
    result += coefficients[1] * (2.0f * kPi / 3.0f * c1 * y);
    result += coefficients[2] * (2.0f * kPi / 3.0f * c1 * z);
    result += coefficients[3] * (2.0f * kPi / 3.0f * c1 * x);
    // Per channel, clamped at zero individually: a red-lit bounce stays red instead of collapsing
    // to the channel average the old luminance path produced.
    return {std::max(result.x, 0.0f), std::max(result.y, 0.0f), std::max(result.z, 0.0f)};
}

GlintSurfaceRadiosity glint_radiosity_card_cpu(
    const GlintSurfaceCard& card, std::span<const GlintBox> boxes, const GlintSun& sun,
    const GlintSurfaceRadianceField& field, std::span<const Vec3> previous_indirect,
    u32 frame_index, const GlintSurfaceConfig& config,
    std::span<const std::array<Vec3, 4>> previous_probes, bool card_captured) {
    GlintSurfaceRadiosity result;
    const u32 spacing = config.probe_spacing;
    const u32 probes_per_axis = kGlintSurfacePageSize / spacing;
    const u32 probe_count = probes_per_axis * probes_per_axis;
    result.probes.assign(probe_count, std::array<Vec3, 4>{});
    const Vec3 normal = glint_card_normal(card);
    const Vec3 axis_u = card.axis_u;
    const Vec3 axis_v = card.axis_v;
    const f32 sh_scale = 2.0f * kPi / static_cast<f32>(kGlintSurfaceProbeRays);
    const bool blend_probes = config.denoise &&
                              previous_probes.size() >= result.probes.size() && frame_index > 0u;

    for (u32 py = 0; py < probes_per_axis; ++py) {
        for (u32 px = 0; px < probes_per_axis; ++px) {
            const u32 probe = py * probes_per_axis + px;
            const Vec2 uv{(static_cast<f32>(px) + 0.5f) / static_cast<f32>(probes_per_axis),
                          (static_cast<f32>(py) + 0.5f) / static_cast<f32>(probes_per_axis)};
            const Vec3 position = glint_card_position(card, uv, 0.0f) + normal * 0.02f;
            std::array<Vec3, 4>& coefficients = result.probes[probe];
            for (u32 ray = 0; ray < kGlintSurfaceProbeRays; ++ray) {
                const Vec3 local = radiosity_direction(probe, ray, frame_index);
                const Vec3 direction =
                    axis_u * local.x + axis_v * local.y + normal * local.z;
                const Vec3 radiance = trace_radiosity_ray(position, direction, boxes, sun, field);
                const f32 y[4] = {0.282095f, 0.488603f * local.y, 0.488603f * local.z,
                                  0.488603f * local.x};
                for (u32 coefficient = 0; coefficient < 4; ++coefficient) {
                    coefficients[coefficient] += radiance * (y[coefficient] * sh_scale);
                }
            }
            if (blend_probes) {
                coefficients = glint_blend_probe_radiosity_cpu(previous_probes[probe], coefficients,
                                                               config, card_captured);
            }
        }
    }

    Vec3 irradiance_sum{};
    for (u32 py = 0; py < probes_per_axis; ++py) {
        for (u32 px = 0; px < probes_per_axis; ++px) {
            const u32 probe = py * probes_per_axis + px;
            irradiance_sum += glint_sh_irradiance(result.probes[probe], normal, axis_u, axis_v);
        }
    }
    if (probe_count > 0) {
        result.average_irradiance = irradiance_sum / static_cast<f32>(probe_count);
    }

    result.indirect_quarter.assign(
        static_cast<usize>(kGlintSurfaceIndirectSize) * kGlintSurfaceIndirectSize, Vec3{});
    for (u32 y = 0; y < kGlintSurfaceIndirectSize; ++y) {
        for (u32 x = 0; x < kGlintSurfaceIndirectSize; ++x) {
            const Vec2 uv{(static_cast<f32>(x) + 0.5f) / static_cast<f32>(kGlintSurfaceIndirectSize),
                          (static_cast<f32>(y) + 0.5f) /
                              static_cast<f32>(kGlintSurfaceIndirectSize)};
            Vec3 irradiance =
                sample_probe_bilinear(result.probes, probes_per_axis, uv, normal, axis_u, axis_v);
            const usize index = static_cast<usize>(y) * kGlintSurfaceIndirectSize + x;
            if (!previous_indirect.empty() && previous_indirect.size() == result.indirect_quarter.size() &&
                frame_index > 0) {
                const f32 alpha = std::clamp(config.radiosity_alpha, 0.0f, 1.0f);
                irradiance = previous_indirect[index] + (irradiance - previous_indirect[index]) * alpha;
            }
            result.indirect_quarter[index] = clamp_irradiance(irradiance);
        }
    }
    return result;
}

std::vector<Vec3> glint_radiosity_bruteforce_cpu(const GlintSurfaceCard& card,
                                                 std::span<const GlintBox> boxes,
                                                 const GlintSun& sun,
                                                 const GlintSurfaceRadianceField& field,
                                                 u32 rays) {
    std::vector<Vec3> result(
        static_cast<usize>(kGlintSurfaceIndirectSize) * kGlintSurfaceIndirectSize, Vec3{});
    const Vec3 normal = glint_card_normal(card);
    const Vec3 axis_u = card.axis_u;
    const Vec3 axis_v = card.axis_v;
    for (u32 y = 0; y < kGlintSurfaceIndirectSize; ++y) {
        for (u32 x = 0; x < kGlintSurfaceIndirectSize; ++x) {
            const Vec2 uv{(static_cast<f32>(x) + 0.5f) / static_cast<f32>(kGlintSurfaceIndirectSize),
                          (static_cast<f32>(y) + 0.5f) /
                              static_cast<f32>(kGlintSurfaceIndirectSize)};
            const Vec3 position = glint_card_position(card, uv, 0.0f) + normal * 0.02f;
            Vec3 sum{};
            for (u32 ray = 0; ray < rays; ++ray) {
                const f32 u1 = (static_cast<f32>(ray) + 0.5f) / static_cast<f32>(rays);
                const f32 u2 = std::fmod(radical_inverse_vdc(ray) + 0.5f, 1.0f);
                const f32 radius = std::sqrt(u1);
                const f32 phi = 2.0f * kPi * u2;
                const f32 z = std::sqrt(std::max(1.0f - u1, 0.0f));
                const Vec3 direction = axis_u * (radius * std::cos(phi)) +
                                       axis_v * (radius * std::sin(phi)) + normal * z;
                sum += trace_radiosity_ray(position, direction, boxes, sun, field);
            }
            result[static_cast<usize>(y) * kGlintSurfaceIndirectSize + x] =
                clamp_irradiance(sum * (kPi / static_cast<f32>(std::max(rays, 1u))));
        }
    }
    return result;
}

Vec3 glint_surface_texel_radiance(const GlintSurfaceTexel& texel) {
    if (!texel.valid) {
        return Vec3{};
    }
    const Vec3 radiance = texel.albedo * ((texel.direct + texel.indirect) / kPi) + texel.emissive;
    return {std::clamp(radiance.x, 0.0f, kGlintMaxRayRadiance),
            std::clamp(radiance.y, 0.0f, kGlintMaxRayRadiance),
            std::clamp(radiance.z, 0.0f, kGlintMaxRayRadiance)};
}

bool glint_find_card_cpu(std::span<const GlintSurfaceCard> cards, const Vec3& world,
                         const Vec3& normal, u32& out_card, Vec2& out_uv, f32& out_depth) {
    out_card = kGlintSurfaceInvalidPage;
    out_uv = {0.5f, 0.5f};
    out_depth = 1.0f;
    f32 best = 1.0e30f;
    for (u32 index = 0; index < cards.size(); ++index) {
        const Vec3 card_normal = glint_card_normal(cards[index]);
        if (dot(normal, card_normal) < 0.25f) {
            continue;
        }
        // A card is a capture plane, not an infinite slab. Reject points farther from the plane
        // than the captured box (at least one metre) so a far-field sky point cannot resolve to a
        // ground or wall card.
        const f32 plane_distance = std::fabs(dot(world - cards[index].center, card_normal));
        if (plane_distance > 1.0f) {
            continue;
        }
        Vec2 uv;
        f32 depth = 0.0f;
        if (!glint_card_uv(cards[index], world, uv, depth)) {
            continue;
        }
        const f32 score = std::fabs(depth) + (1.0f - dot(normal, card_normal));
        if (score < best) {
            best = score;
            out_card = index;
            out_uv = uv;
            out_depth = depth;
        }
    }
    return out_card != kGlintSurfaceInvalidPage;
}

bool glint_find_card_two_sided_cpu(std::span<const GlintSurfaceCard> cards, const Vec3& world,
                                   const Vec3& normal, u32& out_card, Vec2& out_uv,
                                   f32& out_depth) {
    if (glint_find_card_cpu(cards, world, normal, out_card, out_uv, out_depth)) {
        return true;
    }
    return glint_find_card_cpu(cards, world, -normal, out_card, out_uv, out_depth);
}

bool glint_box_intersect_two_sided(const GlintBox& box, const Vec3& origin, const Vec3& direction,
                                   f32 max_distance, f32& out_distance, Vec3& out_normal) {
    const f32 o[3] = {origin.x, origin.y, origin.z};
    const f32 d[3] = {direction.x, direction.y, direction.z};
    const f32 lo[3] = {box.min.x, box.min.y, box.min.z};
    const f32 hi[3] = {box.max.x, box.max.y, box.max.z};
    f32 t_min = 0.0f;
    f32 t_max = max_distance;
    i32 axis = -1;
    f32 axis_sign = 1.0f;
    for (i32 i = 0; i < 3; ++i) {
        if (std::fabs(d[i]) < 1.0e-8f) {
            if (o[i] < lo[i] || o[i] > hi[i]) {
                return false;
            }
            continue;
        }
        const f32 inverse = 1.0f / d[i];
        f32 t0 = (lo[i] - o[i]) * inverse;
        f32 t1 = (hi[i] - o[i]) * inverse;
        f32 sign = -1.0f;
        if (t0 > t1) {
            std::swap(t0, t1);
            sign = 1.0f;
        }
        if (t0 > t_min) {
            t_min = t0;
            axis = i;
            axis_sign = sign;
        }
        t_max = std::min(t_max, t1);
        if (t_min > t_max) {
            return false;
        }
    }
    if (t_max <= 1.0e-5f) {
        return false;
    }
    if (t_min > 1.0e-5f && axis >= 0) {
        out_distance = t_min;
        out_normal = Vec3::zero();
        if (axis == 0) out_normal.x = axis_sign;
        if (axis == 1) out_normal.y = axis_sign;
        if (axis == 2) out_normal.z = axis_sign;
        return true;
    }
    out_distance = t_max;
    out_normal = Vec3{d[0] > 0.0f ? -1.0f : 1.0f, d[1] > 0.0f ? -1.0f : 1.0f,
                      d[2] > 0.0f ? -1.0f : 1.0f};
    return true;
}

Vec3 glint_denoise_reflection_cpu(const Vec3& history, const Vec3& current, f32 alpha) {
    const f32 blend = std::clamp(alpha, 0.0f, 1.0f);
    const Vec3 result = history + (current - history) * blend;
    return {std::clamp(result.x, 0.0f, kGlintMaxRayRadiance),
            std::clamp(result.y, 0.0f, kGlintMaxRayRadiance),
            std::clamp(result.z, 0.0f, kGlintMaxRayRadiance)};
}

namespace {
} // namespace

std::vector<Vec3> glint_denoise_radiosity_cpu(std::span<const Vec3> current,
                                              std::span<const Vec3> history, u32 width,
                                              u32 height, f32 alpha, f32 variance_scale) {
    const usize count = static_cast<usize>(width) * height;
    std::vector<Vec3> result(count);
    if (current.size() < count) {
        return result;
    }
    const f32 blend = std::clamp(alpha, 0.0f, 1.0f);
    const f32 deviation_scale = std::max(variance_scale, 0.0f);
    for (u32 y = 0; y < height; ++y) {
        for (u32 x = 0; x < width; ++x) {
            const usize index = static_cast<usize>(y) * width + x;
            const Vec3 centre = current[index];
            if (!finite_rgb(centre)) {
                result[index] = index < history.size() && finite_rgb(history[index])
                                    ? history[index]
                                    : Vec3::zero();
                continue;
            }
            Vec3 spatial_sum = Vec3::zero();
            f32 spatial_weight = 0.0f;
            f32 luminance_sum = 0.0f;
            f32 luminance_squared = 0.0f;
            f32 samples = 0.0f;
            for (i32 oy = -1; oy <= 1; ++oy) {
                for (i32 ox = -1; ox <= 1; ++ox) {
                    const i32 sx = std::clamp(static_cast<i32>(x) + ox, 0,
                                              static_cast<i32>(width) - 1);
                    const i32 sy = std::clamp(static_cast<i32>(y) + oy, 0,
                                              static_cast<i32>(height) - 1);
                    const Vec3 tap = current[static_cast<usize>(sy) * width + static_cast<usize>(sx)];
                    if (!finite_rgb(tap)) {
                        continue;
                    }
                    const f32 spatial = (ox == 0 ? 1.0f : 0.6f) * (oy == 0 ? 1.0f : 0.6f);
                    const f32 range = 1.0f / (1.0f + std::fabs(luminance(tap) - luminance(centre)));
                    const f32 weight = spatial * range;
                    spatial_sum += tap * weight;
                    spatial_weight += weight;
                    const f32 value = luminance(tap);
                    luminance_sum += value;
                    luminance_squared += value * value;
                    samples += 1.0f;
                }
            }
            Vec3 filtered = spatial_weight > 1.0e-6f ? spatial_sum / spatial_weight : centre;
            const f32 mean = samples > 0.0f ? luminance_sum / samples : luminance(centre);
            const f32 variance =
                samples > 0.0f ? std::max(luminance_squared / samples - mean * mean, 0.0f) : 0.0f;
            const Vec3 previous =
                index < history.size() && finite_rgb(history[index]) ? history[index] : filtered;
            const f32 deviation = std::sqrt(variance) * deviation_scale + 0.001f;
            const Vec3 clamped{std::clamp(previous.x, filtered.x - deviation, filtered.x + deviation),
                               std::clamp(previous.y, filtered.y - deviation, filtered.y + deviation),
                               std::clamp(previous.z, filtered.z - deviation, filtered.z + deviation)};
            Vec3 value = clamped + (filtered - clamped) * blend;
            if (!finite_rgb(value)) {
                value = previous;
            }
            result[index] = {std::clamp(value.x, 0.0f, 64.0f), std::clamp(value.y, 0.0f, 64.0f),
                             std::clamp(value.z, 0.0f, 64.0f)};
        }
    }
    return result;
}

// P1 denoise: edge-aware spatial filter and bounded temporal accumulation. These functions
// mirror shaders/glsl/glint_surface_denoise.comp and glint_surface_probe.comp statement for
// statement so the GPU path has a device-independent reference.
// ---------------------------------------------------------------------------------------------

f32 glint_history_confidence(u32 history_length) {
    if (history_length == 0u) {
        return 0.0f;
    }
    return static_cast<f32>(history_length) / static_cast<f32>(history_length + 1u);
}

f32 glint_denoise_alpha(f32 history_weight, u32 history_length) {
    const f32 retained = std::clamp(history_weight, 0.0f, kGlintSurfaceMaxHistory);
    const f32 floor_alpha = 1.0f - retained;
    const f32 fresh = 1.0f / static_cast<f32>(history_length + 1u);
    return std::clamp(std::max(floor_alpha, fresh), 0.02f, 1.0f);
}

f32 glint_denoise_disocclusion_factor(u32 history_length,
                                      f32 max_disocclusion_frames) noexcept {
    if (!(max_disocclusion_frames > 0.0f) || !std::isfinite(max_disocclusion_frames)) {
        return 0.0f;
    }
    const f32 ratio = static_cast<f32>(history_length) / max_disocclusion_frames;
    return 1.0f - std::clamp(ratio, 0.0f, 1.0f);
}

u32 glint_denoise_sample_count(u32 base_samples, f32 disocclusion_factor) noexcept {
    const f32 t = std::clamp(disocclusion_factor, 0.0f, 1.0f);
    const f32 base = static_cast<f32>(base_samples);
    // lerp(base, 2 * base, t) + 0.5, truncated to u32 (rounds to nearest).
    return static_cast<u32>(base + base * t + 0.5f);
}

f32 glint_pack_num_frames(f32 frames) noexcept {
    return frames / 32.0f;
}

f32 glint_unpack_num_frames(f32 packed) noexcept {
    return packed * 32.0f;
}

GlintRadiosityDenoiseResult glint_denoise_radiosity_edges_cpu(
    std::span<const Vec3> current, std::span<const Vec3> history,
    std::span<const u32> history_lengths, std::span<const GlintSurfaceEdgeSample> surface,
    u32 width, u32 height, const GlintRadiosityDenoiseParams& params, f32 history_reset) {
    const usize count = static_cast<usize>(width) * height;
    GlintRadiosityDenoiseResult result;
    result.values.assign(count, Vec3::zero());
    result.history_lengths.assign(count, 0u);
    if (current.size() < count || width == 0u || height == 0u) {
        return result;
    }
    const f32 deviation_scale = std::max(params.variance_scale, 0.0f);
    const f32 depth_scale = std::max(params.depth_scale, 1.0e-4f);
    const f32 normal_cutoff = std::clamp(params.normal_dot, 0.0f, 1.0f);
    u32 cap = std::max(params.history_cap, 1u);
    if (params.lighting_update_speed > 0.0f) {
        cap = glint_probe_max_frames(cap, params.lighting_update_speed, params.editing);
    }
    const bool has_surface = surface.size() >= count;
    for (u32 y = 0; y < height; ++y) {
        for (u32 x = 0; x < width; ++x) {
            const usize index = static_cast<usize>(y) * width + x;
            const Vec3 centre = current[index];
            const u32 previous_length =
                index < history_lengths.size() ? history_lengths[index] : 0u;
            const f32 confidence = glint_history_confidence(previous_length);
            if (!finite_rgb(centre)) {
                const bool previous_ok = index < history.size() && finite_rgb(history[index]);
                result.values[index] = previous_ok ? history[index] : Vec3::zero();
                result.history_lengths[index] = previous_ok ? std::min(previous_length + 1u, cap) : 0u;
                continue;
            }
            u32 radius = 1u;
            if (params.radius == 1u) {
                radius = 1u;
            } else if (params.radius >= 2u) {
                radius = 2u;
            } else {

                // young using a continuous disocclusion factor rather than the
                // v1 confidence<0.5 step. `> 0.01` matches the filter gate.
                const f32 disocclusion = glint_denoise_disocclusion_factor(
                    previous_length, params.spatial_filter_max_disocclusion_frames);
                if (params.spatial_filter_max_disocclusion_frames > 0.0f) {
                    radius = disocclusion > 0.01f ? 2u : 1u;
                } else {
                    // A young/disoccluded texel needs the wider kernel; a confident history can keep
                    // the 3 x 3 kernel and preserve detail.
                    radius = confidence < 0.5f ? 2u : 1u;
                }
            }
            const f32 sigma = static_cast<f32>(radius);
            const GlintSurfaceEdgeSample centre_surface =
                has_surface ? surface[index] : GlintSurfaceEdgeSample{};
            const Vec3 centre_normal = normalize(centre_surface.normal);
            const f32 centre_luminance = luminance(centre);
            Vec3 spatial_sum = Vec3::zero();
            f32 spatial_weight = 0.0f;
            f32 luminance_sum = 0.0f;
            f32 luminance_squared = 0.0f;
            f32 samples = 0.0f;
            for (i32 oy = -static_cast<i32>(radius); oy <= static_cast<i32>(radius); ++oy) {
                for (i32 ox = -static_cast<i32>(radius); ox <= static_cast<i32>(radius); ++ox) {
                    const i32 sx = std::clamp(static_cast<i32>(x) + ox, 0,
                                              static_cast<i32>(width) - 1);
                    const i32 sy = std::clamp(static_cast<i32>(y) + oy, 0,
                                              static_cast<i32>(height) - 1);
                    const usize tap_index =
                        static_cast<usize>(sy) * width + static_cast<usize>(sx);
                    const Vec3 tap = current[tap_index];
                    if (!finite_rgb(tap)) {
                        continue;
                    }
                    const f32 radius_squared =
                        static_cast<f32>(ox * ox + oy * oy) / (2.0f * sigma * sigma);
                    f32 weight = std::exp(-radius_squared);
                    if (has_surface) {
                        const GlintSurfaceEdgeSample& tap_surface = surface[tap_index];
                        const f32 depth_delta =
                            std::fabs(tap_surface.depth - centre_surface.depth);
                        weight *= std::exp(-depth_delta / depth_scale);
                        const f32 normal_dot =
                            dot(normalize(tap_surface.normal), centre_normal);
                        weight *= normal_dot >= normal_cutoff
                                      ? std::pow(normal_dot, 16.0f)
                                      : 0.0f;
                    }
                    const f32 tap_luminance = luminance(tap);
                    weight *= 1.0f / (1.0f + std::fabs(tap_luminance - centre_luminance));
                    if (!(weight > 0.0f) || !(weight == weight)) {
                        continue;
                    }
                    spatial_sum += tap * weight;
                    spatial_weight += weight;
                    luminance_sum += tap_luminance;
                    luminance_squared += tap_luminance * tap_luminance;
                    samples += 1.0f;
                }
            }
            const Vec3 filtered = spatial_weight > 1.0e-6f ? spatial_sum / spatial_weight : centre;
            const f32 mean = samples > 0.0f ? luminance_sum / samples : centre_luminance;
            const f32 variance =
                samples > 0.0f ? std::max(luminance_squared / samples - mean * mean, 0.0f) : 0.0f;
            const f32 deviation = std::sqrt(variance) * deviation_scale + 0.001f;

            Vec3 previous = filtered;
            bool history_valid = index < history.size() && finite_rgb(history[index]);
            if (history_valid) {
                previous = history[index];
            }
            bool reset = !history_valid || previous_length == 0u;
            if (!reset && history_reset > 0.0f) {
                const f32 previous_luminance = luminance(previous);
                const f32 filtered_luminance = luminance(filtered);
                const f32 largest = std::max({previous_luminance, filtered_luminance, 1.0e-3f});
                if (std::fabs(filtered_luminance - previous_luminance) >
                    history_reset * largest + 0.01f) {
                    reset = true;
                }
            }
            const Vec3 clamped{
                std::clamp(previous.x, filtered.x - deviation, filtered.x + deviation),
                std::clamp(previous.y, filtered.y - deviation, filtered.y + deviation),
                std::clamp(previous.z, filtered.z - deviation, filtered.z + deviation)};
            const f32 alpha =
                reset ? 1.0f : glint_denoise_alpha(params.history_weight, previous_length);
            const Vec3 base = reset ? filtered : clamped;
            Vec3 value = base + (filtered - base) * alpha;
            if (!finite_rgb(value)) {
                value = previous;
            }
            result.values[index] = {std::clamp(value.x, 0.0f, 64.0f),
                                    std::clamp(value.y, 0.0f, 64.0f),
                                    std::clamp(value.z, 0.0f, 64.0f)};
            result.history_lengths[index] = reset ? 1u : std::min(previous_length + 1u, cap);
        }
    }
    return result;
}

std::array<Vec3, 4> glint_blend_probe_radiosity_cpu(const std::array<Vec3, 4>& previous,
                                                    const std::array<Vec3, 4>& current,
                                                    const GlintSurfaceConfig& config,
                                                    bool card_captured) {
    const f32 retained = std::clamp(config.history, 0.0f, kGlintSurfaceMaxHistory);
    f32 alpha = std::clamp(1.0f - retained, 0.02f, 1.0f);
    bool reset = card_captured || retained <= 0.0f;
    const f32 previous_luminance = luminance(previous[0]);
    const f32 current_luminance = luminance(current[0]);
    if (!reset && previous_luminance <= 1.0e-5f && current_luminance > 1.0e-5f) {
        reset = true;
    }
    if (!reset && config.history_reset > 0.0f) {
        const f32 largest = std::max({previous_luminance, current_luminance, 1.0e-3f});
        if (std::fabs(current_luminance - previous_luminance) >
            config.history_reset * largest + 0.01f) {
            reset = true;
        }
    }
    if (reset) {
        alpha = 1.0f;
    }
    std::array<Vec3, 4> result{};
    for (usize coefficient = 0; coefficient < result.size(); ++coefficient) {
        const Vec3 blended = previous[coefficient] +
                             (current[coefficient] - previous[coefficient]) * alpha;
        Vec3 value = finite_rgb(current[coefficient]) && finite_rgb(blended)
                         ? blended
                         : (finite_rgb(previous[coefficient]) ? previous[coefficient]
                                                              : Vec3::zero());
        result[coefficient] = {std::clamp(value.x, -256.0f, 256.0f),
                               std::clamp(value.y, -256.0f, 256.0f),
                               std::clamp(value.z, -256.0f, 256.0f)};
    }
    return result;
}

// ---------------------------------------------------------------------------------------------
// L2 diffuse injection
// ---------------------------------------------------------------------------------------------

f32 glint_clamp_diffuse_weight(f32 weight) {
    if (!(weight == weight)) {
        return kGlintDiffuseDefaultWeight;
    }
    return std::clamp(weight, 0.0f, 1.0f);
}

f32 glint_diffuse_confidence(bool valid, u32 page_level, bool denoise, u32 history_length,
                             f32 parent_confidence) {
    if (!valid) {
        return 0.0f;
    }
    const f32 level_confidence =
        page_level == 0u ? 1.0f : std::clamp(parent_confidence, 0.0f, 1.0f);
    if (!denoise) {
        // Without the filter pass the fourth half is not an accumulation counter. A resident
        // capture is still a complete estimate, so it is fully confident.
        return level_confidence;
    }
    return level_confidence * glint_history_confidence(history_length);
}

Vec3 glint_diffuse_irradiance(const Vec3& indirect_e, f32 max_radiance) {
    if (!finite_rgb(indirect_e)) {
        return Vec3::zero();
    }
    const f32 bound = max_radiance > 0.0f ? max_radiance : kGlintMaxRayRadiance;
    const Vec3 clamped{std::clamp(indirect_e.x, 0.0f, bound),
                       std::clamp(indirect_e.y, 0.0f, bound),
                       std::clamp(indirect_e.z, 0.0f, bound)};
    return clamped * (1.0f / kPi);
}

GlintDiffuseInjection glint_inject_diffuse(bool enabled, f32 weight, const Vec3& l2_indirect_e,
                                           f32 confidence, const Vec3& sky_e_over_pi,
                                           const Vec3& albedo, f32 kd, f32 ao,
                                           f32 max_radiance) {
    GlintDiffuseInjection result;
    const f32 bound = max_radiance > 0.0f ? max_radiance : kGlintMaxRayRadiance;
    Vec3 sky = finite_rgb(sky_e_over_pi) ? sky_e_over_pi : Vec3::zero();
    sky = {std::clamp(sky.x, 0.0f, bound), std::clamp(sky.y, 0.0f, bound),
           std::clamp(sky.z, 0.0f, bound)};
    const f32 diffuse_energy = std::max(kd, 0.0f) * std::max(ao, 0.0f);
    result.diffuse = albedo * (sky * diffuse_energy);
    result.coverage = 0.0f;
    result.irradiance = Vec3::zero();
    if (!enabled || !(weight > 0.0f)) {
        return result;
    }
    // A negative or non-finite atlas value is a miss, not a black bounce: fall back to the sky.
    if (!finite_rgb(l2_indirect_e) || (l2_indirect_e.x < 0.0f && l2_indirect_e.y < 0.0f &&
                                       l2_indirect_e.z < 0.0f)) {
        return result;
    }
    const Vec3 l2_irradiance = glint_diffuse_irradiance(l2_indirect_e, bound);
    const f32 blend = std::clamp(confidence * weight, 0.0f, 1.0f);
    if (!(blend > 0.0f) || !std::isfinite(blend)) {
        return result;
    }
    const Vec3 l2_diffuse = albedo * (l2_irradiance * diffuse_energy);
    // Replacement, not addition: both terms estimate the same diffuse ambient integral.
    result.diffuse = result.diffuse + (l2_diffuse - result.diffuse) * blend;
    result.irradiance = l2_irradiance * blend;
    result.coverage = blend;
    return result;
}

// ---------------------------------------------------------------------------------------------
// Retired-resource ring
// ---------------------------------------------------------------------------------------------

void GlintSurfaceRetireRing::reset(u32 slot_count) {
    // A device keeps at most a handful of submission slots; the clamp only guards a caller that
    // passes 0 or an uninitialised value.
    slots_.clear();
    slots_.resize(std::clamp(slot_count, 1u, 8u));
    stats_ = {};
    next_sequence_ = 0;
    last_destroyed_frame_ = 0;
}

void GlintSurfaceRetireRing::retire(u64 recorded_frame, GlintRetiredBatch batch) {
    if (slots_.empty()) {
        slots_.resize(1);
    }
    batch.recorded_frame = recorded_frame;
    batch.sequence = ++next_sequence_;
    stats_.retired_batches += 1;
    stats_.retired_bytes += batch.bytes;
    slots_[static_cast<usize>(recorded_frame % slots_.size())].batches.push_back(std::move(batch));
}

void GlintSurfaceRetireRing::clear() {
    for (Slot& slot : slots_) {
        for (GlintRetiredBatch& batch : slot.batches) {
            if (destroy_observer_) {
                destroy_observer_(batch);
            }
            stats_.destroyed_batches += 1;
            stats_.destroyed_bytes += batch.bytes;
            last_destroyed_frame_ = std::max(last_destroyed_frame_, batch.recorded_frame);
        }
        slot.batches.clear();
    }
}

usize GlintSurfaceRetireRing::pending_batches() const {
    usize pending = 0;
    for (const Slot& slot : slots_) {
        pending += slot.batches.size();
    }
    return pending;
}

u64 GlintSurfaceRetireRing::pending_bytes() const {
    u64 pending = 0;
    for (const Slot& slot : slots_) {
        for (const GlintRetiredBatch& batch : slot.batches) {
            pending += batch.bytes;
        }
    }
    return pending;
}

// ---------------------------------------------------------------------------------------------
// GPU cache build
// ---------------------------------------------------------------------------------------------

namespace {
} // namespace

} // namespace whale::renderer





