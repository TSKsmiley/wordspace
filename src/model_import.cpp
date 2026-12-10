#include "model_import.h"

#include "json_util.h"

#include <godot_cpp/classes/gltf_document.hpp>
#include <godot_cpp/classes/gltf_state.hpp>
#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/image_texture.hpp>
#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/classes/file_access.hpp>
#include <godot_cpp/classes/standard_material3d.hpp>
#include <godot_cpp/classes/surface_tool.hpp>
#include <godot_cpp/classes/array_mesh.hpp>
#include <godot_cpp/classes/tls_options.hpp>

#include <map>
#include <vector>

using namespace godot;

namespace wordspace {

// ---------------------------------------------------------------- glTF

static Node3D *finish_gltf(Ref<GLTFDocument> doc, Ref<GLTFState> state, Error e, std::string &r_error) {
	if (e != OK) {
		r_error = "could not read the glTF file (error " + std::to_string((int)e) + ")";
		return nullptr;
	}
	Node *scene = doc->generate_scene(state);
	if (!scene) {
		r_error = "the glTF file has no scene";
		return nullptr;
	}
	Node3D *n3 = Object::cast_to<Node3D>(scene);
	if (!n3) {
		// Wrap a non-3D root so the caller can place it.
		n3 = memnew(Node3D);
		n3->add_child(scene);
	}
	return n3;
}

Node3D *import_gltf_file(const String &p_path, std::string &r_error) {
	Ref<GLTFDocument> doc;
	doc.instantiate();
	Ref<GLTFState> state;
	state.instantiate();
	return finish_gltf(doc, state, doc->append_from_file(p_path, state), r_error);
}

Node3D *import_gltf_buffer(const PackedByteArray &p_bytes, const String &p_base_dir, std::string &r_error) {
	Ref<GLTFDocument> doc;
	doc.instantiate();
	Ref<GLTFState> state;
	state.instantiate();
	return finish_gltf(doc, state, doc->append_from_buffer(p_bytes, p_base_dir, state), r_error);
}

// ---------------------------------------------------------------- OBJ

namespace {

struct ObjMaterial {
	Color diffuse = Color(0.8, 0.8, 0.8);
	Color emission = Color(0, 0, 0);
	float alpha = 1.0f;
	float roughness = 0.8f;
	String diffuse_map;
};

Ref<StandardMaterial3D> make_material(const ObjMaterial &m, const String &p_base_dir) {
	Ref<StandardMaterial3D> mat;
	mat.instantiate();
	Color c = m.diffuse;
	c.a = m.alpha;
	mat->set_albedo(c);
	mat->set_roughness(m.roughness);
	if (m.alpha < 0.999f) {
		mat->set_transparency(BaseMaterial3D::TRANSPARENCY_ALPHA);
	}
	if (m.emission != Color(0, 0, 0)) {
		mat->set_feature(BaseMaterial3D::FEATURE_EMISSION, true);
		mat->set_emission(m.emission);
	}
	if (!m.diffuse_map.is_empty() && !p_base_dir.is_empty()) {
		Ref<Image> img = Image::load_from_file(p_base_dir.path_join(m.diffuse_map));
		if (img.is_valid() && !img->is_empty()) {
			img->generate_mipmaps();
			mat->set_texture(BaseMaterial3D::TEXTURE_ALBEDO, ImageTexture::create_from_image(img));
		}
	}
	return mat;
}

void parse_mtl(const String &p_text, std::map<String, ObjMaterial> &r_mats) {
	ObjMaterial *cur = nullptr;
	PackedStringArray lines = p_text.split("\n");
	for (const String &raw : lines) {
		String line = raw.strip_edges();
		PackedStringArray t = line.split(" ", false);
		if (t.is_empty()) {
			continue;
		}
		String k = t[0];
		if (k == "newmtl" && t.size() > 1) {
			cur = &r_mats[line.substr(7).strip_edges()];
		} else if (!cur) {
			continue;
		} else if (k == "Kd" && t.size() >= 4) {
			cur->diffuse = Color(t[1].to_float(), t[2].to_float(), t[3].to_float());
		} else if (k == "Ke" && t.size() >= 4) {
			cur->emission = Color(t[1].to_float(), t[2].to_float(), t[3].to_float());
		} else if (k == "d" && t.size() >= 2) {
			cur->alpha = t[1].to_float();
		} else if (k == "Tr" && t.size() >= 2) {
			cur->alpha = 1.0f - t[1].to_float();
		} else if (k == "Ns" && t.size() >= 2) {
			cur->roughness = CLAMP(1.0f - Math::sqrt(t[1].to_float() / 1000.0f), 0.05f, 1.0f);
		} else if (k == "map_Kd" && t.size() >= 2) {
			cur->diffuse_map = t[t.size() - 1]; // options like -s come before the file name
		}
	}
}

// OBJ index: 1-based, or negative = relative to the end.
bool obj_index(const String &s, int count, int &out) {
	if (s.is_empty()) {
		out = -1;
		return true;
	}
	int i = s.to_int();
	if (i > 0) {
		out = i - 1;
	} else if (i < 0) {
		out = count + i;
	} else {
		return false;
	}
	return out >= 0 && out < count;
}

} // namespace

Node3D *import_obj(const String &p_text, const String &p_base_dir, std::string &r_error) {
	std::vector<Vector3> pos;
	std::vector<Color> vcol;
	std::vector<Vector2> uv;
	std::vector<Vector3> nrm;
	struct Corner {
		int v, t, n;
	};
	struct Group {
		std::vector<Corner> tris; // 3 corners per triangle, in Godot's (clockwise) order
	};
	std::map<String, ObjMaterial> mats;
	std::map<String, Group> groups;
	std::vector<String> group_order;
	String cur_mat = "";

	PackedStringArray lines = p_text.split("\n");
	if (lines.size() > 5000000) {
		r_error = "the OBJ file is too big";
		return nullptr;
	}
	for (const String &raw : lines) {
		String line = raw.strip_edges();
		if (line.is_empty() || line[0] == '#') {
			continue;
		}
		PackedStringArray t = line.split(" ", false);
		String k = t[0];
		if (k == "v" && t.size() >= 4) {
			pos.push_back(Vector3(t[1].to_float(), t[2].to_float(), t[3].to_float()));
			vcol.push_back(t.size() >= 7 ? Color(t[4].to_float(), t[5].to_float(), t[6].to_float()) : Color(1, 1, 1));
		} else if (k == "vt" && t.size() >= 3) {
			uv.push_back(Vector2(t[1].to_float(), 1.0f - t[2].to_float()));
		} else if (k == "vn" && t.size() >= 4) {
			nrm.push_back(Vector3(t[1].to_float(), t[2].to_float(), t[3].to_float()));
		} else if (k == "usemtl") {
			cur_mat = line.substr(6).strip_edges();
		} else if (k == "mtllib" && !p_base_dir.is_empty()) {
			String mtl = FileAccess::get_file_as_string(p_base_dir.path_join(line.substr(6).strip_edges()));
			if (!mtl.is_empty()) {
				parse_mtl(mtl, mats);
			}
		} else if (k == "f" && t.size() >= 4) {
			std::vector<Corner> poly;
			for (int i = 1; i < t.size(); i++) {
				PackedStringArray p = t[i].split("/");
				Corner c{ -1, -1, -1 };
				if (!obj_index(p[0], (int)pos.size(), c.v) || c.v < 0 ||
						(p.size() > 1 && !obj_index(p[1], (int)uv.size(), c.t)) ||
						(p.size() > 2 && !obj_index(p[2], (int)nrm.size(), c.n))) {
					r_error = "bad face index in: " + to_std(line.substr(0, 80));
					return nullptr;
				}
				poly.push_back(c);
			}
			if (!groups.count(cur_mat)) {
				group_order.push_back(cur_mat);
			}
			Group &g = groups[cur_mat];
			// Fan triangulation; OBJ is counter-clockwise, Godot's front faces are clockwise.
			for (size_t i = 1; i + 1 < poly.size(); i++) {
				g.tris.push_back(poly[0]);
				g.tris.push_back(poly[i + 1]);
				g.tris.push_back(poly[i]);
			}
		}
	}
	if (group_order.empty()) {
		r_error = "the OBJ has no faces";
		return nullptr;
	}

	Ref<ArrayMesh> mesh;
	mesh.instantiate();
	for (const String &name : group_order) {
		const Group &g = groups[name];
		bool has_normals = true;
		for (const Corner &c : g.tris) {
			if (c.n < 0) {
				has_normals = false;
				break;
			}
		}
		Ref<SurfaceTool> st;
		st.instantiate();
		st->begin(Mesh::PRIMITIVE_TRIANGLES);
		for (const Corner &c : g.tris) {
			if (has_normals) {
				st->set_normal(nrm[c.n]);
			}
			if (c.t >= 0) {
				st->set_uv(uv[c.t]);
			}
			st->set_color(vcol[c.v]);
			st->add_vertex(pos[c.v]);
		}
		if (!has_normals) {
			st->generate_normals();
		}
		st->index();
		ObjMaterial m;
		if (mats.count(name)) {
			m = mats[name];
		}
		st->set_material(make_material(m, p_base_dir));
		st->commit(mesh);
	}
	Node3D *root = memnew(Node3D);
	MeshInstance3D *mi = memnew(MeshInstance3D);
	mi->set_name("Mesh");
	mi->set_mesh(mesh);
	root->add_child(mi);
	return root;
}

// ---------------------------------------------------------------- download

bool Download::fail(const std::string &p_err) {
	err = p_err;
	done_ok = false;
	http.unref();
	return false;
}

bool Download::open(const std::string &p_url) {
	current_url = p_url;
	data.clear();
	body_length = -1;
	String u = to_godot(p_url);
	bool tls;
	if (u.begins_with("https://")) {
		tls = true;
		u = u.substr(8);
	} else if (u.begins_with("http://")) {
		tls = false;
		u = u.substr(7);
	} else {
		return fail("only http:// and https:// URLs work");
	}
	int slash = u.find("/");
	String hostport = slash < 0 ? u : u.substr(0, slash);
	path = to_std(slash < 0 ? String("/") : u.substr(slash));
	String host = hostport;
	int port = tls ? 443 : 80;
	int colon = hostport.rfind(":");
	if (colon > 0) {
		host = hostport.substr(0, colon);
		port = hostport.substr(colon + 1).to_int();
	}
	http.instantiate();
	requested = false;
	Error e = http->connect_to_host(host, port, tls ? TLSOptions::client() : Ref<TLSOptions>());
	if (e != OK) {
		return fail("could not connect to " + to_std(host));
	}
	return true;
}

bool Download::start(const std::string &p_url, std::string &r_error) {
	data.clear();
	elapsed = 0.0;
	redirects = 0;
	if (!open(p_url)) {
		r_error = err;
		return false;
	}
	return true;
}

bool Download::poll(double p_delta) {
	if (http.is_null()) {
		return false;
	}
	elapsed += p_delta;
	if (elapsed > 120.0) {
		return fail("download timed out after 120 s");
	}
	http->poll();
	HTTPClient::Status st = http->get_status();
	if (st == HTTPClient::STATUS_RESOLVING || st == HTTPClient::STATUS_CONNECTING || st == HTTPClient::STATUS_REQUESTING) {
		return true;
	}
	if (!requested) {
		if (st != HTTPClient::STATUS_CONNECTED) {
			return fail("could not connect (status " + std::to_string((int)st) + ")");
		}
		PackedStringArray headers;
		headers.push_back("User-Agent: Wordspace/0.1");
		headers.push_back("Accept: */*");
		if (http->request(HTTPClient::METHOD_GET, to_godot(path), headers) != OK) {
			return fail("request failed");
		}
		requested = true;
		return true;
	}
	if (st != HTTPClient::STATUS_BODY && st != HTTPClient::STATUS_CONNECTED && st != HTTPClient::STATUS_DISCONNECTED) {
		// Servers that close the connection right after the body (HTTP/1.0) can land here
		// with the whole file already read.
		if (st == HTTPClient::STATUS_CONNECTION_ERROR && body_length > 0 && data.size() == body_length) {
			done_ok = true;
			http.unref();
			return false;
		}
		return fail("connection error (status " + std::to_string((int)st) + ")");
	}
	if (!http->has_response()) {
		return fail("the server closed the connection");
	}
	int code = http->get_response_code();
	if (code >= 300 && code < 400) {
		Dictionary h = http->get_response_headers_as_dictionary();
		Array keys = h.keys();
		for (int i = 0; i < keys.size(); i++) {
			if (String(keys[i]).to_lower() == "location") {
				if (++redirects > 5) {
					return fail("too many redirects");
				}
				String loc = h[keys[i]];
				if (loc.begins_with("/")) {
					String base = to_godot(current_url);
					int sep = base.find("/", base.find("//") + 2);
					loc = (sep < 0 ? base : base.substr(0, sep)) + loc;
				}
				return open(to_std(loc));
			}
		}
		return fail("redirect without a Location header");
	}
	if (code != 200) {
		return fail("HTTP " + std::to_string(code));
	}
	if (st == HTTPClient::STATUS_BODY) {
		body_length = http->get_response_body_length();
		if (body_length > MAX_BYTES) {
			return fail("the file is too big (max 200 MB)");
		}
		data.append_array(http->read_response_body_chunk());
		if (data.size() > MAX_BYTES) {
			return fail("the file is too big (max 200 MB)");
		}
		return true;
	}
	done_ok = true;
	http.unref();
	return false;
}

} // namespace wordspace
