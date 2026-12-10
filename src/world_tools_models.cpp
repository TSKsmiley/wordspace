// The model library: search Poly Haven's CC0 models and import them, with all
// their textures, into the world folder. Downloads run a step per frame and the
// tool call is answered when everything has arrived.
#include "world_tools.h"

#include "json_util.h"

#include <godot_cpp/classes/dir_access.hpp>
#include <godot_cpp/classes/file_access.hpp>
#include <godot_cpp/classes/os.hpp>

#include <algorithm>
#include <cctype>

using nlohmann::json;
using namespace godot;

namespace wordspace {

namespace {

// Tests point this at a local mock with WORDSPACE_LIBRARY_API.
std::string library_api() {
	String env = OS::get_singleton()->get_environment("WORDSPACE_LIBRARY_API");
	return env.is_empty() ? std::string("https://api.polyhaven.com") : to_std(env);
}

std::string lower(std::string s) {
	std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)std::tolower(c); });
	return s;
}

std::vector<std::string> words(const std::string &s) {
	std::vector<std::string> out;
	std::string cur;
	for (char c : lower(s)) {
		if (std::isalnum((unsigned char)c)) {
			cur += c;
		} else if (!cur.empty()) {
			out.push_back(cur);
			cur.clear();
		}
	}
	if (!cur.empty()) {
		out.push_back(cur);
	}
	return out;
}

// "armchairs" should find "armchair", "plants" should find "plant".
std::string stem(const std::string &w) {
	if (w.size() > 4 && w.compare(w.size() - 3, 3, "ies") == 0) {
		return w.substr(0, w.size() - 3) + "y";
	}
	if (w.size() > 3 && w.back() == 's' && w[w.size() - 2] != 's') {
		return w.substr(0, w.size() - 1);
	}
	return w;
}

bool contains(const std::string &hay, const std::string &needle) {
	return hay.find(needle) != std::string::npos;
}

// A relative path from the API that is safe to write under our folder.
bool safe_relative(const String &p) {
	return !p.is_empty() && !p.is_absolute_path() && !p.contains("..") && !p.begins_with("/") && !p.contains("\\") && !p.contains(":");
}

ToolResult fail(const std::string &msg) {
	return { msg, true };
}

} // namespace

String WorldTools::library_dir(const std::string &p_id) const {
	return s.world_dir.path_join("models").path_join("library").path_join(to_godot(p_id).validate_filename());
}

ToolResult WorldTools::defer_download(const std::string &p_url, PendingImport::Kind p_kind, const json &a) {
	auto dl = std::make_unique<Download>();
	std::string e;
	if (!dl->start(p_url, e)) {
		return fail(e);
	}
	PendingImport job;
	job.token = next_token++;
	job.download = std::move(dl);
	job.args = a;
	job.kind = p_kind;
	imports.push_back(std::move(job));
	ToolResult r;
	r.defer_token = imports.back().token;
	return r;
}

json WorldTools::run_search(const json &a) const {
	std::vector<std::string> q = words(a.value("query", std::string()));
	for (std::string &w : q) {
		w = stem(w);
	}
	size_t limit = (size_t)std::clamp(a.value("limit", 10), 1, 50);
	struct Hit {
		double score;
		const LibraryAsset *asset;
	};
	std::vector<Hit> hits;
	for (const LibraryAsset &m : catalog) {
		std::string name = lower(m.name), cat = lower(m.category), id = lower(m.id);
		double score = 0.0;
		int matched = 0;
		for (const std::string &w : q) {
			double best = 0.0;
			for (const std::string &nw : words(m.name)) {
				if (stem(nw) == w) best = std::max(best, 4.0);
			}
			if (contains(name, w)) best = std::max(best, 2.5);
			for (const std::string &t : m.tags) {
				std::string lt = lower(t);
				if (stem(lt) == w) best = std::max(best, 3.0);
				else if (contains(lt, w)) best = std::max(best, 1.5);
			}
			if (contains(cat, w)) best = std::max(best, 2.0);
			if (contains(id, w)) best = std::max(best, 1.0);
			if (best > 0) matched++;
			score += best;
		}
		if (score <= 0) {
			continue;
		}
		if (!q.empty() && matched == (int)q.size()) {
			score *= 2.0; // every word matched
		}
		score += std::log10(1.0 + (double)m.downloads) * 0.1; // popular models tend to be better
		hits.push_back({ score, &m });
	}
	std::sort(hits.begin(), hits.end(), [](const Hit &x, const Hit &y) { return x.score > y.score; });
	json out = json::array();
	for (size_t i = 0; i < hits.size() && i < limit; i++) {
		const LibraryAsset &m = *hits[i].asset;
		json tags = json::array();
		for (size_t t = 0; t < m.tags.size() && t < 8; t++) {
			tags.push_back(m.tags[t]);
		}
		out.push_back({ { "library_id", m.id }, { "name", m.name }, { "category", m.category }, { "tags", tags } });
	}
	json res = { { "results", out }, { "library_size", catalog.size() }, { "credit", "Models from Poly Haven (polyhaven.com), CC0." } };
	if (out.empty()) {
		res["hint"] = "Nothing matched. Try a simpler or more general word, or build it with create_node.";
	}
	return res;
}

ToolResult WorldTools::search_models(const json &a) {
	if (words(a.value("query", std::string())).empty()) {
		return fail("give a query, e.g. \"chair\"");
	}
	if (catalog_loaded) {
		return { run_search(a), false };
	}
	return defer_download(library_api() + "/assets?type=models", PendingImport::CATALOG, a);
}

ToolResult WorldTools::import_library_model(const json &a) {
	std::string id = a["library_id"].get<std::string>();
	if (id.empty() || to_godot(id).validate_filename() != to_godot(id)) {
		return fail("library_id looks wrong; use one from search_models");
	}
	std::string res = a.value("resolution", std::string("1k"));
	// Already downloaded at this resolution: load from disk.
	String marker = library_dir(id).path_join(to_godot(res) + ".main");
	if (FileAccess::file_exists(marker)) {
		String main = library_dir(id).path_join(FileAccess::get_file_as_string(marker).strip_edges());
		if (FileAccess::file_exists(main)) {
			std::string e;
			Node3D *m = import_gltf_file(main, e);
			if (!m) {
				return fail(e);
			}
			ToolResult r = place_model(m, a, "library:" + id);
			if (!r.is_error) {
				r.value["credit"] = "Poly Haven, CC0";
			}
			return r;
		}
	}
	return defer_download(library_api() + "/files/" + id, PendingImport::LIBRARY_FILES, a);
}

bool WorldTools::step_job(PendingImport &p) {
	auto answer = [&](ToolResult r) {
		if (s.mcp) {
			s.mcp->complete(p.token, std::move(r));
		}
		return false;
	};
	if (!p.download->ok()) {
		std::string what = p.kind == PendingImport::CATALOG ? "the model library" : "the model";
		return answer(fail("could not download " + what + ": " + p.download->error() + " (" + p.download->url() + ")"));
	}

	switch (p.kind) {
		case PendingImport::URL:
			finish_import(p);
			return false;

		case PendingImport::CATALOG: {
			json body = json::parse(to_std(p.download->body().get_string_from_utf8()), nullptr, false);
			if (!body.is_object()) {
				return answer(fail("the model library sent something unexpected"));
			}
			catalog.clear();
			for (auto it = body.begin(); it != body.end(); ++it) {
				const json &v = it.value();
				if (!v.is_object()) {
					continue;
				}
				LibraryAsset m;
				m.id = it.key();
				m.name = v.value("name", m.id);
				if (v.contains("category") && v["category"].is_string()) {
					m.category = v["category"].get<std::string>();
				}
				if (v.contains("categories") && v["categories"].is_array()) {
					for (const json &c : v["categories"]) {
						if (c.is_string()) {
							m.category += (m.category.empty() ? "" : ", ") + c.get<std::string>();
						}
					}
				}
				if (v.contains("tags") && v["tags"].is_array()) {
					for (const json &t : v["tags"]) {
						if (t.is_string()) {
							m.tags.push_back(t.get<std::string>());
						}
					}
				}
				if (v.contains("download_count") && v["download_count"].is_number()) {
					m.downloads = v["download_count"].get<int64_t>();
				}
				catalog.push_back(std::move(m));
			}
			catalog_loaded = true;
			return answer({ run_search(p.args), false });
		}

		case PendingImport::LIBRARY_FILES: {
			std::string id = p.args["library_id"].get<std::string>();
			json body = json::parse(to_std(p.download->body().get_string_from_utf8()), nullptr, false);
			if (!body.is_object() || !body.contains("gltf") || !body["gltf"].is_object() || body["gltf"].empty()) {
				return answer(fail("no glTF version of \"" + id + "\" in the library; try another result"));
			}
			const json &by_res = body["gltf"];
			std::string res = p.args.value("resolution", std::string("1k"));
			if (!by_res.contains(res)) {
				// Smallest available, e.g. "1k" before "2k".
				std::string best;
				for (auto it = by_res.begin(); it != by_res.end(); ++it) {
					if (best.empty() || std::atoi(it.key().c_str()) < std::atoi(best.c_str())) {
						best = it.key();
					}
				}
				res = best;
			}
			const json g = by_res[res].is_object() ? by_res[res].value("gltf", json()) : json();
			if (!g.is_object() || !g.value("url", json()).is_string()) {
				return answer(fail("the library entry for \"" + id + "\" has no glTF file"));
			}
			String dir = library_dir(id);
			String main_url = to_godot(g["url"].get<std::string>());
			String main_name = main_url.get_file().split("?")[0].validate_filename();
			p.queue.clear();
			p.queue.push_back({ g["url"].get<std::string>(), dir.path_join(main_name) });
			if (g.contains("include") && g["include"].is_object()) {
				for (auto it = g["include"].begin(); it != g["include"].end(); ++it) {
					String rel = to_godot(it.key());
					if (!safe_relative(rel) || !it.value().value("url", json()).is_string()) {
						continue;
					}
					p.queue.push_back({ it.value()["url"].get<std::string>(), dir.path_join(rel) });
				}
			}
			p.main_file = dir.path_join(main_name);
			p.args["resolution"] = res;
			p.kind = PendingImport::LIBRARY_FETCH;
			std::string e;
			if (!p.download->start(p.queue.front().first, e)) {
				return answer(fail(e));
			}
			return true;
		}

		case PendingImport::LIBRARY_FETCH: {
			String dest = p.queue.front().second;
			DirAccess::make_dir_recursive_absolute(dest.get_base_dir());
			Ref<FileAccess> f = FileAccess::open(dest, FileAccess::WRITE);
			if (f.is_null()) {
				return answer(fail("could not write " + to_std(dest)));
			}
			f->store_buffer(p.download->body());
			f->close();
			p.queue.erase(p.queue.begin());
			if (!p.queue.empty()) {
				std::string e;
				if (!p.download->start(p.queue.front().first, e)) {
					return answer(fail(e));
				}
				return true;
			}
			std::string id = p.args["library_id"].get<std::string>();
			String marker = library_dir(id).path_join(to_godot(p.args["resolution"].get<std::string>()) + ".main");
			Ref<FileAccess> mf = FileAccess::open(marker, FileAccess::WRITE);
			if (mf.is_valid()) {
				mf->store_string(p.main_file.get_file());
				mf->close();
			}
			std::string e;
			Node3D *m = import_gltf_file(p.main_file, e);
			if (!m) {
				return answer(fail(e));
			}
			ToolResult r = place_model(m, p.args, "library:" + id);
			if (!r.is_error) {
				r.value["credit"] = "Poly Haven, CC0";
			}
			return answer(r);
		}
	}
	return false;
}

} // namespace wordspace
