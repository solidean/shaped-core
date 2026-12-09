#pragma once

#include <clean-core/bytes/hash128.hh> // cc::hash128
#include <clean-core/common/assert.hh>
#include <clean-core/common/utility.hh> // cc::forward, cc::move
#include <clean-core/container/pinned_data.hh>
#include <shaped-viewer/fwd.hh>
#include <shaped-viewer/impl/content_hash.hh>
#include <shaped-viewer/scene/tg_objects.hh>
#include <typed-geometry/geometry/primitives/triangle.hh>
#include <typed-geometry/linalg/pos.hh>

/// A triangle surface in either of its two layouts — a raw triangle list or an indexed one — behind one type.
///
/// `indices` empty means raw: 3 consecutive positions form a triangle, so the position count must be a multiple of 3.
/// Otherwise the positions are a pool the indices name: 3 consecutive indices form a triangle, each index < positions.size().
/// Triangle order — and with it `PrimitiveIndex()`, which per-triangle data is indexed by — follows the index buffer whenever there is one.
///
/// Triangles are the only surface sv traces, so this is the only geometry kind today; a point cloud or a volume would be its own type next to it, not a variant inside it.
///
/// Both buffers are pinned, so the geometry keeps its memory alive whatever the authoring range does next.
/// `hash` is the content key the resource managers cache by: equal contents must carry equal hashes, or an acquire hands back the wrong geometry.
/// The two named constructors are the only way to fill one — they are what keeps payload and hash in sync.
/// They hash through sv::impl's shared seeds, so the key survives the trip through `triangle_data::from` / `indexed_triangle_data::from`.
struct sv::triangle_geometry
{
    cc::pinned_data<tg::pos3f const> positions;

    /// empty for a raw triangle list; otherwise 3 indices per triangle
    cc::pinned_data<u32 const> indices;

    cc::hash128 hash;

    /// Where each of `positions` was in the last frame drawn, for a mesh that deforms: as many, in the same order; empty for one that holds its shape.
    /// Set by `with_previous_positions`, and no part of `hash`: they say how the surface moved, not what it is.
    cc::pinned_data<tg::pos3f const> previous_positions;
    cc::hash128 previous_hash;

    /// Pins `triangles` and hashes their bytes.
    ///
    /// A tg::triangle3f is three contiguous positions, so the pin is reinterpreted onto the position buffer rather than copied:
    /// the stored positions ARE the caller's triangles, and the "multiple of 3" precondition is the type's rather than a runtime check.
    ///
    /// The parameter is a template because `cc::make_pinned_data` picks its strategy from what it is handed —
    /// a pin or shared_ptr is shared as is, an owning rvalue is moved in, and only a borrow or an lvalue is deep-copied.
    /// A `cc::span` parameter would collapse all four onto the copy.
    template <class Triangles>
    [[nodiscard]] static triangle_geometry create_from_triangles(Triangles&& triangles)
    {
        // A triangle IS its three positions, with nothing around them — which is what lets the pin be reinterpreted rather than unpacked.
        static_assert(sizeof(tg::triangle3f) == 3 * sizeof(tg::pos3f));

        cc::pinned_data<tg::triangle3f const> pinned = cc::make_pinned_data(cc::forward<Triangles>(triangles));
        auto positions = pinned.reinterpret_as<tg::pos3f const>();
        auto const hash = cc::hash128::create(positions.span().as_bytes(), impl::position_hash_seed);
        return {.positions = cc::move(positions), .hash = hash};
    }

    /// Pins `positions` as a raw triangle list — 3 consecutive positions per triangle, so the count must be a multiple
    /// of 3 — and hashes their bytes.
    ///
    /// The same payload and key `triangle_data::create` produces, for a caller who holds positions rather than
    /// `tg::triangle3f`s.
    template <class Positions>
    [[nodiscard]] static triangle_geometry create_from_positions(Positions&& positions)
    {
        cc::pinned_data<tg::pos3f const> pinned = cc::make_pinned_data(cc::forward<Positions>(positions));
        auto const hash = cc::hash128::create(pinned.span().as_bytes(), impl::position_hash_seed);
        return {.positions = cc::move(pinned), .hash = hash};
    }

    /// The faces of `objects` as a raw triangle list, wound as tg winds them; a quad face becomes two triangles.
    /// `objects` is one tg object with `faces()` (or a triangle or quad itself), or a range of them, in any scalar.
    template <class Objects>
    [[nodiscard]] static triangle_geometry create_from_faces(Objects const& objects)
    {
        auto triangles = cc::vector<tg::triangle3f>();
        if constexpr (has_tg_faces<Objects>)
            impl::append_faces(objects, triangles);
        else
            for (auto const& o : objects)
                impl::append_faces(o, triangles);
        return create_from_triangles(cc::move(triangles));
    }

    /// Pins both buffers and combines their digests into the content hash.
    /// `indices.size()` must be a multiple of 3, and every index must be < `positions.size()`.
    template <class Positions, class Indices>
    [[nodiscard]] static triangle_geometry create_from_indexed_triangles(Positions&& positions, Indices&& indices)
    {
        cc::pinned_data<tg::pos3f const> pinned_positions = cc::make_pinned_data(cc::forward<Positions>(positions));
        cc::pinned_data<u32 const> pinned_indices = cc::make_pinned_data(cc::forward<Indices>(indices));
        auto const hash
            = impl::combine_digests(cc::hash128::create(pinned_positions.span().as_bytes(), impl::position_hash_seed),
                                    cc::hash128::create(pinned_indices.span().as_bytes(), impl::index_hash_seed));
        return {.positions = cc::move(pinned_positions), .indices = cc::move(pinned_indices), .hash = hash};
    }

    /// This geometry having been at `previous` in the last frame drawn, one position per vertex of `positions`.
    ///
    /// A temporal denoiser and an upscaler find a deforming surface's history through it; without it the surface counts as still.
    /// Only a mesh placed with `mesh_lifetime::frame` reads it, and it uploads them beside its positions.
    /// The megakernel does not: its motion guide is the camera's alone.
    /// Once the surface rests, place it without them, or it goes on reporting its last motion.
    template <class Positions>
    [[nodiscard]] triangle_geometry with_previous_positions(Positions&& previous) const
    {
        auto g = *this;
        g.previous_positions = cc::make_pinned_data(cc::forward<Positions>(previous));
        CC_ASSERT(g.previous_positions.size() == positions.size(), "a previous position per vertex");
        g.previous_hash = cc::hash128::create(g.previous_positions.span().as_bytes(), impl::position_hash_seed);
        return g;
    }

    [[nodiscard]] bool is_indexed() const { return !indices.empty(); }
    [[nodiscard]] bool is_empty() const { return positions.empty(); }

    [[nodiscard]] isize vertex_count() const { return positions.size(); }
    [[nodiscard]] isize triangle_count() const { return (is_indexed() ? indices.size() : positions.size()) / 3; }
};
