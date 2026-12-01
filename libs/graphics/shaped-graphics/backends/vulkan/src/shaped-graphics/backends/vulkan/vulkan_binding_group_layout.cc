#include <clean-core/common/assert.hh>
#include <clean-core/string/format.hh>
#include <shaped-graphics/backends/vulkan/vulkan_binding_group_layout.hh>
#include <shaped-graphics/backends/vulkan/vulkan_context.hh>
#include <shaped-graphics/backends/vulkan/vulkan_sampler.hh>
#include <shaped-graphics/backends/vulkan/vulkan_view_desc.hh>
#include <shaped-graphics/binding/impl/layout_hash.hh>

namespace sg::backend::vulkan
{
namespace
{
// Vulkan keeps sampled images and samplers as separate descriptor types, which sg's binding_type already does too —
// so this is one-to-one rather than the combined-descriptor translation some APIs need.
VkDescriptorType to_vk_descriptor_type(sg::binding_type t)
{
    switch (t)
    {
    case sg::binding_type::constants_buffer:
        return VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    case sg::binding_type::buffer:
    case sg::binding_type::bytes:
        // Vulkan has one storage-buffer type; read-only versus read-write is the shader's declaration and the
        // barrier's access, not a different descriptor.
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
    CC_UNREACHABLE("unhandled binding_type in to_vk_descriptor_type");
}

/// The stages a binding is visible to, as vulkan's mask.
///
/// An EMPTY set means the binding never said, which is what every hand-written binding does and what reflection did
/// before it carried a stage — so it stays VK_SHADER_STAGE_ALL, exactly the behaviour this replaced.
/// Vulkan is happy to be told more stages than actually read a binding; the reason to narrow it is that WebGPU is not,
/// and a field nothing consumes is a field that quietly stops being true.
[[nodiscard]] VkShaderStageFlags to_vk_stage_flags(sg::shader_stages visibility)
{
    if (visibility.is_empty())
        return VK_SHADER_STAGE_ALL;

    auto flags = VkShaderStageFlags(0);
    auto const add = [&](sg::shader_stage s, VkShaderStageFlagBits bit)
    {
        if (visibility.has(s))
            flags |= bit;
    };

    add(sg::shader_stage::vertex, VK_SHADER_STAGE_VERTEX_BIT);
    add(sg::shader_stage::tessellation_control, VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT);
    add(sg::shader_stage::tessellation_evaluation, VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT);
    add(sg::shader_stage::geometry, VK_SHADER_STAGE_GEOMETRY_BIT);
    add(sg::shader_stage::fragment, VK_SHADER_STAGE_FRAGMENT_BIT);
    add(sg::shader_stage::compute, VK_SHADER_STAGE_COMPUTE_BIT);
    add(sg::shader_stage::raygen, VK_SHADER_STAGE_RAYGEN_BIT_KHR);
    add(sg::shader_stage::closest_hit, VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR);
    add(sg::shader_stage::any_hit, VK_SHADER_STAGE_ANY_HIT_BIT_KHR);
    add(sg::shader_stage::miss, VK_SHADER_STAGE_MISS_BIT_KHR);
    add(sg::shader_stage::intersection, VK_SHADER_STAGE_INTERSECTION_BIT_KHR);
    add(sg::shader_stage::callable, VK_SHADER_STAGE_CALLABLE_BIT_KHR);
    add(sg::shader_stage::task, VK_SHADER_STAGE_TASK_BIT_EXT);
    add(sg::shader_stage::mesh, VK_SHADER_STAGE_MESH_BIT_EXT);
    return flags;
}
} // namespace

namespace
{
/// The most elements an unbounded binding of `type` holds: the device's per-stage limit for its kind, capped so a
/// layout's capacity stays a size a descriptor heap's offsets can carry.
u32 unbounded_capacity_of(vulkan_context const& ctx, sg::binding_type type)
{
    auto const& limits = ctx.device_properties().limits;
    auto limit = limits.maxPerStageDescriptorSampledImages;
    switch (type)
    {
    case sg::binding_type::image:
        limit = limits.maxPerStageDescriptorStorageImages;
        break;
    case sg::binding_type::buffer:
    case sg::binding_type::bytes:
        limit = limits.maxPerStageDescriptorStorageBuffers;
        break;
    default:
        break;
    }
    constexpr auto k_most = u32(1) << 16;
    return limit < k_most ? limit : k_most;
}
} // namespace

cc::result<vulkan_binding_group_layout_handle> vulkan_binding_group_layout::create(
    vulkan_context& ctx,
    cc::span<sg::binding const> bindings,
    cc::span<sg::named_sampler const> static_samplers)
{
    auto const hash = sg::impl::binding_group_layout_hash(bindings, static_samplers);

    // One entry per binding slot: the static sampler declared for it, or null.
    // Every group built from the layout writes that sampler's descriptor into its own range.
    auto slot_samplers = cc::vector<VkSampler>::create_filled(bindings.size(), VkSampler(VK_NULL_HANDLE));

    for (isize i = 0; i < bindings.size(); ++i)
    {
        auto const& b = bindings[i];
        if (!sg::is_sampler(b.type))
            continue;

        // A sampler binding is static iff its name appears in the layout's static sampler list.
        for (auto const& s : static_samplers)
            if (s.name == b.name)
            {
                slot_samplers[i] = ctx._samplers.acquire(s.sampler);
                if (slot_samplers[i] == VK_NULL_HANDLE)
                    return cc::error(
                        cc::format("binding_group_layout: could not create the static sampler for '{}'", s.name));
                break;
            }
    }

    // A Vulkan set numbers every descriptor in one namespace, so two bindings may not share an index.
    // HLSL has two more namespaces — the register space, and the register class behind t/s/u/b — and a layout
    // reflected from it routinely collides here.
    // Caught with the names rather than left to the validation layer, which reports a binding number and not which
    // two bindings own it.
    for (isize i = 0; i < bindings.size(); ++i)
        for (isize j = i + 1; j < bindings.size(); ++j)
            if (bindings[i].index == bindings[j].index)
                return cc::error(cc::format("binding_group_layout: '{}' and '{}' are both at index {} — a vulkan "
                                            "descriptor set numbers every binding in one namespace, so a register "
                                            "space cannot tell two of them apart",
                                            bindings[i].name, bindings[j].name, bindings[i].index));

    // An unbounded binding, which the context placed last, is the layout's capacity: each group takes what it binds.
    auto unbounded_capacity = u32(0);
    auto vk_bindings = cc::vector<VkDescriptorSetLayoutBinding>::create_uninitialized(bindings.size());
    auto vk_flags = cc::vector<VkDescriptorBindingFlags>::create_filled(bindings.size(), VkDescriptorBindingFlags(0));
    for (isize i = 0; i < bindings.size(); ++i)
    {
        auto const& b = bindings[i];
        auto count = b.count;
        if (b.is_unbounded())
        {
            count = unbounded_capacity_of(ctx, b.type);
            unbounded_capacity = count;
            vk_flags[i] = VK_DESCRIPTOR_BINDING_VARIABLE_DESCRIPTOR_COUNT_BIT | VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT;
        }
        vk_bindings[i] = VkDescriptorSetLayoutBinding{
            .binding = b.index,
            .descriptorType = to_vk_descriptor_type(b.type),
            .descriptorCount = count,
            .stageFlags = to_vk_stage_flags(b.visibility),
            .pImmutableSamplers = nullptr,
        };
    }
    auto const flags_info = VkDescriptorSetLayoutBindingFlagsCreateInfo{
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO,
        .bindingCount = u32(vk_flags.size()),
        .pBindingFlags = vk_flags.data(),
    };

    auto const info = VkDescriptorSetLayoutCreateInfo{
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .pNext = unbounded_capacity > 0 ? &flags_info : nullptr,
        // A layout used with descriptor buffers has to say so at creation; it cannot also be allocated from a pool.
        .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_DESCRIPTOR_BUFFER_BIT_EXT,
        .bindingCount = u32(vk_bindings.size()),
        .pBindings = vk_bindings.data(),
    };

    VkDescriptorSetLayout layout = VK_NULL_HANDLE;
    if (VkResult const r = vkCreateDescriptorSetLayout(ctx._device, &info, nullptr, &layout); r != VK_SUCCESS)
        return vulkan_error(r, "vkCreateDescriptorSetLayout failed");

    // The size and the per-binding offsets are the device's answer, not ours: a descriptor's size is a device property,
    // and the driver is free to lay a set out with padding between bindings.
    VkDeviceSize layout_size = 0;
    ctx._descriptor_functions.get_layout_size(ctx._device, layout, &layout_size);

    auto binding_offsets = cc::vector<isize>::create_uninitialized(bindings.size());
    for (isize i = 0; i < bindings.size(); ++i)
    {
        VkDeviceSize offset = 0;
        ctx._descriptor_functions.get_binding_offset(ctx._device, layout, bindings[i].index, &offset);
        binding_offsets[i] = isize(offset);
    }
    // AMD's driver sizes a variable-count binding at no elements where the spec says its whole capacity
    // (docs/bugs-external/amd-vulkan-variable-count-layout-size-omits-binding).
    if (unbounded_capacity > 0)
    {
        auto const last = bindings.size() - 1;
        auto const full
            = binding_offsets[last] + isize(unbounded_capacity) * descriptor_size_of(ctx, bindings[last].type);
        if (isize(layout_size) < full)
            layout_size = VkDeviceSize(full);
    }

    auto owned = cc::vector<sg::binding>::create_copy_of(bindings);
    auto owned_samplers = cc::vector<sg::named_sampler>::create_copy_of(static_samplers);
    return vulkan_binding_group_layout_handle(std::make_shared<vulkan_binding_group_layout>(
        ctx, hash, cc::move(owned), cc::move(owned_samplers), layout, cc::move(slot_samplers), isize(layout_size),
        cc::move(binding_offsets), unbounded_capacity));
}

isize vulkan_binding_group_layout::group_size_in_bytes(isize unbounded_count) const
{
    if (_unbounded_capacity == 0)
        return _size_in_bytes;
    // the device's layout size assumes the whole capacity; the last binding is where a group's own count ends it
    auto const last = bindings().size() - 1;
    return _binding_offsets[last] + unbounded_count * descriptor_size_of(_ctx, bindings()[last].type);
}

isize vulkan_binding_group_layout::descriptor_offset_of(isize slot, int element) const
{
    auto const& b = bindings()[slot];
    CC_ASSERT(element >= 0 && element < int(b.is_unbounded() ? _unbounded_capacity : b.count), "element is outside the "
                                                                                               "binding's count");
    return _binding_offsets[slot] + isize(element) * descriptor_size_of(_ctx, b.type);
}

void vulkan_binding_group_layout::release_backend_objects()
{
    if (_layout != VK_NULL_HANDLE)
        vkDestroyDescriptorSetLayout(_ctx._device, _layout, nullptr);
    _layout = VK_NULL_HANDLE;
    _slot_samplers.clear();
}

vulkan_binding_group_layout::~vulkan_binding_group_layout()
{
    this->release_backend_objects();
}
} // namespace sg::backend::vulkan

namespace sg::backend::vulkan
{
cc::result<vulkan_binding_group_layout_handle> vulkan_context::create_vulkan_binding_group_layout(
    cc::span<sg::binding const> bindings,
    cc::span<sg::named_sampler const> static_samplers)
{
    // a layout that reaches a tlas is the earliest sign of a hardware trace
    for (auto const& b : bindings)
        if (b.type == sg::binding_type::acceleration_structure && !b.traced_in_software)
            warm_up_builder();
    return vulkan_binding_group_layout::create(*this, bindings, static_samplers);
}
} // namespace sg::backend::vulkan
