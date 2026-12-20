#include "image_loader.h"

#include <godot_cpp/classes/class_db_singleton.hpp>
#include <godot_cpp/classes/file_access.hpp>
#include <godot_cpp/classes/resource_loader.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>

using namespace godot;

namespace wordspace {

namespace {

bool starts(const PackedByteArray &b, const char *sig, size_t n, size_t at = 0) {
	if ((size_t)b.size() < at + n) {
		return false;
	}
	return std::memcmp(b.ptr() + at, sig, n) == 0;
}

} // namespace

std::string sniff_image_format(const PackedByteArray &p_bytes, const String &p_name_hint) {
	if (starts(p_bytes, "\x89PNG\r\n\x1a\n", 8)) return "png";
	if (starts(p_bytes, "\xff\xd8\xff", 3)) return "jpg";
	if (starts(p_bytes, "RIFF", 4) && starts(p_bytes, "WEBP", 4, 8)) return "webp";
	if (starts(p_bytes, "BM", 2) && p_bytes.size() > 26) return "bmp";
	// SVG: text that has an <svg element near the start (after an optional XML prolog and comments).
	int64_t n = std::min<int64_t>(p_bytes.size(), 4096);
	std::string head((const char *)p_bytes.ptr(), (size_t)n);
	size_t first = head.find_first_not_of(" \t\r\n\xef\xbb\xbf");
	if (first != std::string::npos && head[first] == '<' && head.find("<svg") != std::string::npos) {
		return "svg";
	}
	String ext = p_name_hint.get_extension().to_lower();
	if (ext == "tga") return "tga";
	return "";
}

Ref<Image> decode_image(const PackedByteArray &p_bytes, const std::string &p_format, std::string &r_error, int p_svg_side) {
	Ref<Image> img;
	img.instantiate();
	Error e = ERR_FILE_UNRECOGNIZED;
	if (p_format == "png") e = img->load_png_from_buffer(p_bytes);
	else if (p_format == "jpg") e = img->load_jpg_from_buffer(p_bytes);
	else if (p_format == "webp") e = img->load_webp_from_buffer(p_bytes);
	else if (p_format == "bmp") e = img->load_bmp_from_buffer(p_bytes);
	else if (p_format == "tga") e = img->load_tga_from_buffer(p_bytes);
	else if (p_format == "svg") {
		// Draw once at its own size to learn it, then at a size that looks sharp in VR.
		e = img->load_svg_from_buffer(p_bytes, 1.0);
		if (e == OK && !img->is_empty()) {
			double longest = std::max(img->get_width(), img->get_height());
			double scale = std::clamp((double)p_svg_side / std::max(longest, 1.0), 0.05, 64.0);
			if (std::abs(scale - 1.0) > 0.01) {
				e = img->load_svg_from_buffer(p_bytes, (float)scale);
			}
		}
	} else {
		r_error = "not an image file Wordspace can read (PNG, JPG, WebP, BMP, TGA or SVG)";
		return Ref<Image>();
	}
	if (e != OK || img->is_empty()) {
		r_error = "could not decode the " + p_format + " image (damaged or unsupported variant)";
		return Ref<Image>();
	}
	return img;
}

Ref<ImageTexture> make_texture(Ref<Image> p_image) {
	int w = p_image->get_width(), h = p_image->get_height();
	bool alpha = p_image->detect_alpha() != Image::ALPHA_NONE;
	if (p_image->is_compressed()) {
		p_image->decompress();
	}
	int longest = std::max(w, h);
	if (longest > MAX_IMAGE_SIDE) {
		double f = (double)MAX_IMAGE_SIDE / longest;
		p_image->resize(std::max(1, (int)std::lround(w * f)), std::max(1, (int)std::lround(h * f)), Image::INTERPOLATE_LANCZOS);
	}
	if (!p_image->has_mipmaps()) {
		p_image->generate_mipmaps();
	}
	Ref<ImageTexture> t = ImageTexture::create_from_image(p_image);
	if (t.is_valid()) {
		t->set_meta("width", w);
		t->set_meta("height", h);
		t->set_meta("has_alpha", alpha);
	}
	return t;
}

} // namespace wordspace

namespace {

Ref<ImageFileLoader> installed;

const char *EXTS[] = { "png", "jpg", "jpeg", "webp", "bmp", "tga", "svg" };

} // namespace

PackedStringArray ImageFileLoader::_get_recognized_extensions() const {
	PackedStringArray out;
	for (const char *e : EXTS) {
		out.push_back(e);
	}
	return out;
}

bool ImageFileLoader::_recognize_path(const String &p_path, const StringName &p_type) const {
	// res:// images go through the engine's import system as usual.
	if (p_path.begins_with("res://") || p_path.begins_with("uid://")) {
		return false;
	}
	String ext = p_path.get_extension().to_lower();
	for (const char *e : EXTS) {
		if (ext == e) {
			return true;
		}
	}
	return false;
}

bool ImageFileLoader::_handles_type(const StringName &p_type) const {
	return ClassDBSingleton::get_singleton()->is_parent_class("ImageTexture", p_type);
}

String ImageFileLoader::_get_resource_type(const String &p_path) const {
	return _recognize_path(p_path, StringName()) ? String("ImageTexture") : String();
}

bool ImageFileLoader::_exists(const String &p_path) const {
	return FileAccess::file_exists(p_path);
}

Variant ImageFileLoader::_load(const String &p_path, const String &p_original_path, bool p_use_sub_threads, int32_t p_cache_mode) const {
	PackedByteArray bytes = FileAccess::get_file_as_bytes(p_path);
	if (bytes.is_empty()) {
		return (int)ERR_FILE_CANT_OPEN;
	}
	std::string err;
	Ref<Image> img = wordspace::decode_image(bytes, wordspace::sniff_image_format(bytes, p_path), err);
	if (img.is_null()) {
		return (int)ERR_FILE_CORRUPT;
	}
	return wordspace::make_texture(img);
}

void ImageFileLoader::install() {
	if (installed.is_null()) {
		installed.instantiate();
		ResourceLoader::get_singleton()->add_resource_format_loader(installed, true);
	}
}

void ImageFileLoader::uninstall() {
	if (installed.is_valid()) {
		ResourceLoader::get_singleton()->remove_resource_format_loader(installed);
		installed.unref();
	}
}
