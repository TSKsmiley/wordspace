// Loading arbitrary 3D models at runtime: glTF 2.0 (.gltf/.glb) through Godot's
// GLTFDocument, Wavefront OBJ (+ MTL colours and textures) with our own parser,
// and a small poll-driven HTTP(S) downloader for models given by URL.
#pragma once

#include <godot_cpp/classes/http_client.hpp>
#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>

#include <string>

namespace wordspace {

// p_base_dir: where relative texture/buffer paths are looked up ("" = none).
godot::Node3D *import_gltf_file(const godot::String &p_path, std::string &r_error);
godot::Node3D *import_gltf_buffer(const godot::PackedByteArray &p_bytes, const godot::String &p_base_dir, std::string &r_error);
godot::Node3D *import_obj(const godot::String &p_text, const godot::String &p_base_dir, std::string &r_error);

// Downloads one URL, following redirects. Call poll() each frame until it returns
// false, then check ok() / error() / body().
class Download {
public:
	bool start(const std::string &p_url, std::string &r_error);
	bool poll(double p_delta); // true while still working
	bool ok() const { return done_ok; }
	const std::string &error() const { return err; }
	const godot::PackedByteArray &body() const { return data; }
	const std::string &url() const { return current_url; }

	static constexpr int64_t MAX_BYTES = 200ll * 1024 * 1024;

private:
	bool open(const std::string &p_url);
	bool fail(const std::string &p_err);

	godot::Ref<godot::HTTPClient> http;
	std::string current_url;
	std::string path;
	bool requested = false;
	int redirects = 0;
	double elapsed = 0.0;
	int64_t body_length = -1;
	bool done_ok = false;
	std::string err;
	godot::PackedByteArray data;
};

} // namespace wordspace
