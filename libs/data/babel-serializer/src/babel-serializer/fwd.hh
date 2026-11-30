#pragma once

#include <babel-data/fwd.hh>

/// Aggregate forward declarations for babel-serializer.
/// babel-data's fwd.hh declares `namespace babel` itself plus the base64 / JSON / markdown half; this one adds
/// every format layered on top — babel::sqlite, babel::obj, babel::stl, babel::gltf, babel::fbx, babel::font, babel::png,
/// babel::jpg, babel::hdr, babel::pfm, babel::dds, babel::ktx2, babel::tga, the babel::bcn block decoders, the babel::image
/// aggregator over the image codecs, and babel::chrome_trace.
/// Each owns its own header; include that header directly when it is all you need.

namespace babel::chrome_trace
{
struct write_options;
} // namespace babel::chrome_trace

namespace babel::obj
{
struct corner;
struct face;
struct group;
struct data;
struct texture_map;
struct material;

/// The domain every recording site in babel::obj is attributed to.
CC_REC_DECLARE_DOMAIN(g_rec_domain);
} // namespace babel::obj

namespace babel::font
{
enum class glyph_id : u16;
enum class outline_format : u8;
struct face_metrics;
struct horizontal_metric;
struct glyf_point;
struct glyf_component;
struct glyf_outline;
class face;

/// The domain every recording site in babel::font is attributed to.
CC_REC_DECLARE_DOMAIN(g_rec_domain);
} // namespace babel::font

namespace babel::stl
{
enum class container : u8;
struct data;

/// The domain every recording site in babel::stl is attributed to.
CC_REC_DECLARE_DOMAIN(g_rec_domain);
} // namespace babel::stl

namespace babel::gltf
{
// The index roles.
// A forward declaration must repeat the underlying type exactly, hence the `: int` here too.
enum class buffer_index : int;
enum class buffer_view_index : int;
enum class accessor_index : int;
enum class mesh_index : int;
enum class node_index : int;
enum class scene_index : int;
enum class material_index : int;
enum class texture_index : int;
enum class image_index : int;
enum class sampler_index : int;
enum class light_index : int;
enum class camera_index : int;
enum class skin_index : int;
enum class animation_index : int;

enum class container : u8;
enum class issue_kind : u8;
enum class component_type : u16;
enum class accessor_type : u8;
enum class primitive_mode : u8;
enum class buffer_target : u16;
enum class alpha_mode : u8;
enum class filter : u16;
enum class wrap_mode : u16;
enum class light_type : u8;
enum class camera_type : u8;
enum class meshopt_mode : u8;
enum class meshopt_filter : u8;
enum class interpolation : u8;
enum class animation_path : u8;

struct issue;
struct asset_info;
struct buffer;
struct meshopt_compression;
struct buffer_view;
struct buffer_view_decode;
struct accessor_decode;
struct extension;
struct accessor;
struct attribute;
struct primitive;
struct mesh;
struct node;
struct scene;
struct texture_ref;
struct material;
struct texture;
struct image;
struct sampler;
struct light;
struct camera;
struct skin;
struct animation_sampler;
struct animation_channel;
struct animation;
struct accessor_view;
struct read_options;
struct data;

/// The domain every recording site in babel::gltf is attributed to.
CC_REC_DECLARE_DOMAIN(g_rec_domain);
} // namespace babel::gltf

namespace babel::fbx
{
// The index roles; a forward declaration must repeat the underlying type exactly.
enum class node_index : int;
enum class mesh_index : int;
enum class material_index : int;
enum class texture_index : int;
enum class light_index : int;

enum class encoding : u8;
enum class axis : u8;
enum class inherit_mode : u8;
enum class property_type : u8;
enum class wrap_mode : u8;
enum class light_type : u8;
enum class light_decay : u8;
enum class issue_kind : u8;

struct issue;
struct file_info;
struct scene_settings;
struct transform;
struct face;
template <class T>
struct corner_attribute;
struct uv_set;
struct color_set;
struct mesh;
struct property;
struct material_texture;
struct material;
struct texture;
struct light;
struct node;
struct read_options;
struct data;
struct loading;

/// The domain every recording site in babel::fbx is attributed to.
CC_REC_DECLARE_DOMAIN(g_rec_domain);
} // namespace babel::fbx

namespace babel::sqlite
{
enum class error_code : u8;
enum class column_kind : u8;
enum class journal_mode : u8;
struct error;
struct row;
struct blob_location;
class statement;
class blob_handle;
class transaction;
class database;

/// The domain every recording site in babel::sqlite is attributed to.
CC_REC_DECLARE_DOMAIN(g_rec_domain);
} // namespace babel::sqlite

namespace babel::png
{
enum class color_type : u8;
enum class interlace_method : u8;
enum class component : u8;
struct text_entry;
struct physical_dimensions;
struct data;

/// The domain every recording site in babel::png is attributed to.
CC_REC_DECLARE_DOMAIN(g_rec_domain);
} // namespace babel::png

namespace babel::jpg
{
enum class subsampling : u8;
enum class density_unit : u8;
struct density;
struct data;

/// The domain every recording site in babel::jpg is attributed to.
CC_REC_DECLARE_DOMAIN(g_rec_domain);
} // namespace babel::jpg

namespace babel::hdr
{
enum class pixel_format : u8;
struct header_variable;
struct data;

/// The domain every recording site in babel::hdr is attributed to.
CC_REC_DECLARE_DOMAIN(g_rec_domain);
} // namespace babel::hdr

namespace babel::pfm
{
enum class endianness : u8;
struct data;

/// The domain every recording site in babel::pfm is attributed to.
CC_REC_DECLARE_DOMAIN(g_rec_domain);
} // namespace babel::pfm

namespace babel::bcn
{
struct rgba8_block;
struct rgba32f_block;
} // namespace babel::bcn

namespace babel::dds
{
enum class pixel_format : u8;
enum class alpha_mode : u8;
enum class dimension : u8;
struct pixel_format_header;
struct header;
struct subresource;
struct data;
struct decode_options;

/// The domain every recording site in babel::dds is attributed to.
CC_REC_DECLARE_DOMAIN(g_rec_domain);
} // namespace babel::dds

namespace babel::ktx2
{
enum class format : u32;
enum class supercompression : u32;
struct level_index;
struct header;
struct key_value;
struct subresource;
struct data;
struct read_options;

/// The domain every recording site in babel::ktx2 is attributed to.
CC_REC_DECLARE_DOMAIN(g_rec_domain);
} // namespace babel::ktx2

namespace babel::webp
{
struct data;

/// The domain every recording site in babel::webp is attributed to.
CC_REC_DECLARE_DOMAIN(g_rec_domain);
} // namespace babel::webp

namespace babel::tga
{
enum class image_type : u8;
struct data;
struct read_options;

/// The domain every recording site in babel::tga is attributed to.
CC_REC_DECLARE_DOMAIN(g_rec_domain);
} // namespace babel::tga

namespace babel::image
{
enum class format : u8;
enum class component : u8;
struct image;
struct read_options;

/// The domain every recording site in babel::image is attributed to.
CC_REC_DECLARE_DOMAIN(g_rec_domain);
} // namespace babel::image
