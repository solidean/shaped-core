#include <clean-core/common/assert.hh>
#include <shaped-graphics/backends/vulkan/vulkan_acceleration_structure.hh>
#include <shaped-graphics/backends/vulkan/vulkan_barrier.hh>
#include <shaped-graphics/backends/vulkan/vulkan_buffer.hh>
#include <shaped-graphics/backends/vulkan/vulkan_context.hh>
#include <shaped-graphics/backends/vulkan/vulkan_format.hh>
#include <shaped-graphics/backends/vulkan/vulkan_texture.hh>
#include <shaped-graphics/backends/vulkan/vulkan_view_desc.hh>
#include <shaped-graphics/barrier/access_inference.hh>

namespace sg::backend::vulkan
{
namespace
{
[[nodiscard]] VkImageViewType to_vk_image_view_type(sg::texture_view_dimension d)
{
    switch (d)
    {
    case sg::texture_view_dimension::tex_1d:
        return VK_IMAGE_VIEW_TYPE_1D;
    case sg::texture_view_dimension::tex_1d_array:
        return VK_IMAGE_VIEW_TYPE_1D_ARRAY;
    case sg::texture_view_dimension::tex_2d:
    case sg::texture_view_dimension::tex_2d_ms:
        // Vulkan has no separate multisampled view type; the image's sample count already says so.
        return VK_IMAGE_VIEW_TYPE_2D;
    case sg::texture_view_dimension::tex_2d_array:
    case sg::texture_view_dimension::tex_2d_ms_array:
        return VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    case sg::texture_view_dimension::tex_3d:
        return VK_IMAGE_VIEW_TYPE_3D;
    case sg::texture_view_dimension::cube:
        return VK_IMAGE_VIEW_TYPE_CUBE;
    case sg::texture_view_dimension::cube_array:
        return VK_IMAGE_VIEW_TYPE_CUBE_ARRAY;
    }
    CC_UNREACHABLE("unhandled texture_view_dimension");
}

/// The descriptor type a binding declares, which decides both its size and which arm of the data union to fill.
[[nodiscard]] VkDescriptorType descriptor_type_of(sg::binding_type t)
{
    switch (t)
    {
    case sg::binding_type::constants_buffer:
        return VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    case sg::binding_type::buffer:
    case sg::binding_type::bytes:
        return VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    case sg::binding_type::texture:
        return VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    case sg::binding_type::image:
        return VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    case sg::binding_type::sampler:
        return VK_DESCRIPTOR_TYPE_SAMPLER;
    case sg::binding_type::acceleration_structure:
        return VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
    }
    CC_UNREACHABLE("unhandled binding_type");
}

/// The byte extent of a buffer view, whichever shape it takes.
[[nodiscard]] VkDeviceSize view_size_of(sg::raw_buffer_view const& v)
{
    return v.shape == sg::view_shape::structured ? VkDeviceSize(v.element_count * v.stride_in_bytes)
                                                 : VkDeviceSize(v.size_in_bytes);
}
} // namespace

vulkan_image_view_cache::~vulkan_image_view_cache()
{
    shutdown();
}

void vulkan_image_view_cache::shutdown()
{
    auto const destroy_all = [&](cc::mutex<view_map>& guarded)
    {
        guarded.lock(
            [&](view_map& views)
            {
                for (auto const& [key, view] : views)
                    if (view != VK_NULL_HANDLE)
                        vkDestroyImageView(_ctx._device, view, nullptr);
                views.clear();
            });
    };
    destroy_all(_views);
}

VkImageView acquire_attachment_view(vulkan_context& ctx,
                                    vulkan_texture const& texture,
                                    sg::epoch epoch,
                                    sg::texture_view_dimension dimension,
                                    sg::pixel_format format,
                                    sg::subresource_range const& range,
                                    cc::vector<VkImageView>& created)
{
    return texture._attachment_views.lock(
        [&](cc::vector<vulkan_texture::attachment_view>& views) -> VkImageView
        {
            vulkan_texture::attachment_view* stale = nullptr;
            for (auto& entry : views)
            {
                if (entry.epoch != epoch)
                {
                    if (stale == nullptr)
                        stale = &entry;
                    continue;
                }
                if (entry.dimension == dimension && entry.format == format && entry.range == range)
                    return entry.view;
            }

            auto const info = VkImageViewCreateInfo{
                .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                .image = texture._image,
                .viewType = to_vk_image_view_type(dimension),
                .format = to_vk_format(format),
                .subresourceRange =
                    {
                        .aspectMask = vk_aspect_mask_from(range, format),
                        .baseMipLevel = u32(range.mip_range.start),
                        .levelCount = u32(range.mip_range.end - range.mip_range.start),
                        .baseArrayLayer = u32(range.array_range.start),
                        .layerCount = u32(range.array_range.end - range.array_range.start),
                    },
            };

            VkImageView view = VK_NULL_HANDLE;
            [[maybe_unused]] VkResult const r = vkCreateImageView(ctx._device, &info, nullptr, &view);
            CC_ASSERT(r == VK_SUCCESS, "vkCreateImageView failed for a rendering-scope attachment");

            // A stale entry's view is not destroyed here: it is in the created list of whichever list made it.
            auto const entry = vulkan_texture::attachment_view{.epoch = epoch,
                                                               .dimension = dimension,
                                                               .format = format,
                                                               .range = range,
                                                               .view = view};
            if (stale != nullptr)
                *stale = entry;
            else
                views.push_back(entry);
            created.push_back(view);
            return view;
        });
}

VkImageView vulkan_image_view_cache::acquire(sg::raw_texture_view const& view)
{
    CC_ASSERT(view.texture != nullptr, "a texture view with no texture has no image view");
    auto const& texture = static_cast<vulkan_texture const&>(*view.texture);
    auto const key = vulkan_image_view_key{
        .texture_identity = texture._identity,
        .bound_as = view.bound_as,
        .dimension = view.view_dimension,
        .format = view.format,
        .range = view.range,
        .depth_slice_range = view.depth_slice_range,
    };

    return _views.lock(
        [&](view_map& views) -> VkImageView
        {
            if (auto const* existing = views.get_ptr(key); existing != nullptr)
                return *existing;

            auto const info = VkImageViewCreateInfo{
                .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                .image = texture._image,
                .viewType = to_vk_image_view_type(view.view_dimension),
                // The view's own format, not the texture's: a view is allowed to reinterpret.
                .format = to_vk_format(view.format),
                .subresourceRange =
                    {
                        .aspectMask = vk_aspect_mask_from(view.range, view.format),
                        .baseMipLevel = u32(view.range.mip_range.start),
                        .levelCount = u32(view.range.mip_range.end - view.range.mip_range.start),
                        .baseArrayLayer = u32(view.range.array_range.start),
                        .layerCount = u32(view.range.array_range.end - view.range.array_range.start),
                    },
            };

            VkImageView created = VK_NULL_HANDLE;
            VkResult const r = vkCreateImageView(_ctx._device, &info, nullptr, &created);
            CC_ASSERT(r == VK_SUCCESS, "vkCreateImageView failed for a bound texture view");
            views[key] = created;
            forget_with_texture(texture, _views, key);
            return created;
        });
}

void vulkan_image_view_cache::forget_with_texture(sg::raw_texture const& texture,
                                                  cc::mutex<view_map>& map,
                                                  vulkan_image_view_key key)
{
    // Runs where the texture's own deferred release runs, so the view goes at the same moment the VkImage does.
    // `this` outlives every texture: the cache belongs to the context, and a texture cannot survive it.
    texture.add_finalizer(
        [this, &map, key]
        {
            VkImageView doomed = VK_NULL_HANDLE;
            map.lock(
                [&](view_map& views)
                {
                    if (auto const* existing = views.get_ptr(key); existing != nullptr)
                    {
                        doomed = *existing;
                        views.erase(key);
                    }
                });
            if (doomed != VK_NULL_HANDLE)
                vkDestroyImageView(_ctx._device, doomed, nullptr);
        });
}

isize descriptor_size_of(vulkan_context const& ctx, sg::binding_type type)
{
    auto const& p = ctx.descriptor_buffer_properties();
    switch (type)
    {
    case sg::binding_type::constants_buffer:
        return isize(p.uniformBufferDescriptorSize);
    case sg::binding_type::buffer:
    case sg::binding_type::bytes:
        return isize(p.storageBufferDescriptorSize);
    case sg::binding_type::texture:
        return isize(p.sampledImageDescriptorSize);
    case sg::binding_type::image:
        return isize(p.storageImageDescriptorSize);
    case sg::binding_type::sampler:
        return isize(p.samplerDescriptorSize);
    case sg::binding_type::acceleration_structure:
        return isize(p.accelerationStructureDescriptorSize);
    }
    CC_UNREACHABLE("unhandled binding_type in descriptor_size_of");
}

void write_view_descriptor(vulkan_context& ctx,
                           vulkan_image_view_cache& image_views,
                           sg::binding const& binding,
                           sg::raw_view const& view,
                           byte* dst)
{
    CC_ASSERT(dst != nullptr, "no destination for a descriptor write");

    auto const type = descriptor_type_of(binding.type);
    auto const size = size_t(descriptor_size_of(ctx, binding.type));

    auto info = VkDescriptorGetInfoEXT{.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_GET_INFO_EXT, .type = type};

    // Storage that must outlive the vkGetDescriptorEXT call below, since the info holds pointers into it.
    VkDescriptorAddressInfoEXT address = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_ADDRESS_INFO_EXT};
    VkDescriptorImageInfo image = {};

    if (sg::is_vacant(view))
    {
        // A vacant array element still occupies a descriptor, and an unwritten one in a bound set is undefined.
        // The binding is the only source of shape here: the element carries no resource, which is exactly why the
        // declared type and dimension have to be on the binding rather than inferred from the view.
        write_null_descriptor(ctx, binding.type, dst);
        return;
    }

    if (auto const* buffer_view = sg::try_as_buffer_view(view); buffer_view != nullptr)
    {
        auto const& buffer = static_cast<vulkan_buffer const&>(*buffer_view->buffer);
        // A view of 0 bytes is a null, as a vacant element is: an empty buffer has no VkBuffer and so no address.
        // Bindings refuse it where it may not be one: see libs/graphics/shaped-graphics/docs/concepts/bindings.md.
        if (buffer.size_in_bytes() == 0 || view_size_of(*buffer_view) == 0)
        {
            write_null_descriptor(ctx, binding.type, dst);
            return;
        }
        CC_ASSERT(buffer._device_address != 0, "a bound buffer has no device address");

        address.address = buffer._device_address + VkDeviceSize(buffer_view->offset_in_bytes);
        address.range = view_size_of(*buffer_view);
        address.format = VK_FORMAT_UNDEFINED; // only a texel buffer carries one, which sg has no vocabulary for yet

        if (type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER)
            info.data.pUniformBuffer = &address;
        else
            info.data.pStorageBuffer = &address;
    }
    else if (auto const* texture_view = sg::try_as_texture_view(view); texture_view != nullptr)
    {
        image.imageView = image_views.acquire(*texture_view);
        // The layout a descriptor is read in.
        // RADV reports descriptorBufferImageLayoutIgnored, but the spec does not guarantee that — so the honest
        // answer is the layout the access tracker actually transitions to for this view class.
        image.imageLayout = vk_layout_from(sg::shader_layout_of(texture_view->bound_as));

        if (type == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE)
            info.data.pStorageImage = &image;
        else
            info.data.pSampledImage = &image;
    }
    else if (auto const* tlas_view = sg::try_as_tlas_view(view); tlas_view != nullptr)
    {
        // A descriptor names the structure by device address, the same way a TLAS instance names a BLAS.
        //
        // A null TLAS is legal and binds the null acceleration structure, which every ray misses — so address 0 is a
        // valid descriptor rather than an error, and there is nothing to keep alive for it.
        // It is the nullDescriptor feature that makes it writable at all; vkGetDescriptorEXT rejects address 0 without
        // it, which is why device creation requires VK_EXT_robustness2.
        // A partitioned tlas has no structure object a descriptor could name, so it writes the null one: only a trace
        // by address, SGL's own SPIR-V, reaches it.
        info.data.accelerationStructure = 0;
        if (tlas_view->tlas != nullptr)
        {
            auto const target = trace_target_of(*tlas_view->tlas);
            CC_ASSERT(target.address != 0, "a bound acceleration structure has no device address");
            info.data.accelerationStructure = u64(target.descriptor_address);
        }
    }
    else
        CC_UNREACHABLE("unhandled raw_view arm in write_view_descriptor");

    ctx._descriptor_functions.get_descriptor(ctx._device, &info, size, dst);
}

void write_null_descriptor(vulkan_context& ctx, sg::binding_type type, byte* dst)
{
    CC_ASSERT(dst != nullptr, "no destination for a descriptor write");
    CC_ASSERT(!sg::is_sampler(type), "a sampler descriptor always names a sampler; there is no null one");

    // Every member of the data union null, and an acceleration structure at address 0, which is what the
    // nullDescriptor feature of VK_EXT_robustness2 — required at device creation — makes a valid request.
    auto const info = VkDescriptorGetInfoEXT{.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_GET_INFO_EXT,
                                             .type = descriptor_type_of(type),
                                             .data = {}};
    ctx._descriptor_functions.get_descriptor(ctx._device, &info, size_t(descriptor_size_of(ctx, type)), dst);
}

void write_sampler_descriptor(vulkan_context& ctx, VkSampler sampler, byte* dst)
{
    CC_ASSERT(dst != nullptr, "no destination for a descriptor write");
    CC_ASSERT(sampler != VK_NULL_HANDLE, "a sampler descriptor needs a sampler");

    auto const info = VkDescriptorGetInfoEXT{
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_GET_INFO_EXT,
        .type = VK_DESCRIPTOR_TYPE_SAMPLER,
        .data = {.pSampler = &sampler},
    };
    ctx._descriptor_functions.get_descriptor(ctx._device, &info,
                                             size_t(descriptor_size_of(ctx, sg::binding_type::sampler)), dst);
}
} // namespace sg::backend::vulkan
