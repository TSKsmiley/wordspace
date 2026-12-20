// Pictures as textures at runtime. Godot only loads PNG/JPG through its editor import step,
// so an image file Claude brings in (images/ in the world folder) would not load in the
// exported app. ImageFileLoader is a resource loader for plain image files outside res://:
// load("user://worlds/default/images/cat.png") gives an ImageTexture anywhere, in tools,
// in behaviors, and when a saved world refers to the file. Saved worlds keep only the path.
#pragma once

#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/image_texture.hpp>
#include <godot_cpp/classes/resource_format_loader.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>

#include <string>

namespace wordspace {

// Longest side of a texture made from an image file; bigger pictures are scaled down (VRAM on the headset).
constexpr int MAX_IMAGE_SIDE = 4096;

// Format of an image file from its first bytes: "png", "jpg", "webp", "bmp", "tga", "svg", or "" if
// it isn't one we read. p_name_hint (a file name) is only used for TGA, which has no signature.
std::string sniff_image_format(const godot::PackedByteArray &p_bytes, const godot::String &p_name_hint = godot::String());

// Decodes an image file. SVG is drawn so its longest side is about p_svg_side pixels.
godot::Ref<godot::Image> decode_image(const godot::PackedByteArray &p_bytes, const std::string &p_format,
		std::string &r_error, int p_svg_side = 1024);

// A texture ready for 3D: scaled to MAX_IMAGE_SIDE, with mipmaps. Sets metadata width/height
// (of the file) and has_alpha on the texture.
godot::Ref<godot::ImageTexture> make_texture(godot::Ref<godot::Image> p_image);

} // namespace wordspace

class ImageFileLoader : public godot::ResourceFormatLoader {
	GDCLASS(ImageFileLoader, godot::ResourceFormatLoader)

protected:
	static void _bind_methods() {}

public:
	godot::PackedStringArray _get_recognized_extensions() const override;
	bool _recognize_path(const godot::String &p_path, const godot::StringName &p_type) const override;
	bool _handles_type(const godot::StringName &p_type) const override;
	godot::String _get_resource_type(const godot::String &p_path) const override;
	bool _exists(const godot::String &p_path) const override;
	godot::Variant _load(const godot::String &p_path, const godot::String &p_original_path, bool p_use_sub_threads, int32_t p_cache_mode) const override;

	// Registers one loader in front of the engine's (it only takes paths outside res://).
	static void install();
	static void uninstall();
};
