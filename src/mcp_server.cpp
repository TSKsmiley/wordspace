#include "mcp_server.h"
#include "version.h"

#include <httplib.h>

#include <chrono>

using nlohmann::json;

namespace wordspace {

static const char *DEFAULT_PROTOCOL_VERSION = "2025-06-18";

McpServer::McpServer() = default;

McpServer::~McpServer() {
	stop();
}

void McpServer::set_tools(json p_tools) {
	std::lock_guard<std::mutex> lock(tools_mutex);
	tools = std::move(p_tools);
}

bool McpServer::start(const std::string &host, int port) {
	if (running.load()) {
		return true;
	}
	server = std::make_unique<httplib::Server>();

	server->Post("/mcp", [this](const httplib::Request &req, httplib::Response &res) {
		json body = json::parse(req.body, nullptr, false);
		if (body.is_discarded()) {
			json err = { { "jsonrpc", "2.0" }, { "id", nullptr },
				{ "error", { { "code", -32700 }, { "message", "Parse error" } } } };
			res.status = 400;
			res.set_content(err.dump(), "application/json");
			return;
		}

		if (body.is_array()) {
			json out = json::array();
			for (const json &item : body) {
				bool notification = false;
				json r = handle_rpc(item, notification);
				if (!notification) {
					out.push_back(r);
				}
			}
			if (out.empty()) {
				res.status = 202;
				return;
			}
			res.set_content(out.dump(), "application/json");
			return;
		}

		bool notification = false;
		json r = handle_rpc(body, notification);
		if (notification) {
			res.status = 202;
			return;
		}
		res.set_content(r.dump(), "application/json");
	});

	// We don't offer a server-to-client SSE stream.
	server->Get("/mcp", [](const httplib::Request &, httplib::Response &res) {
		res.status = 405;
	});
	server->Delete("/mcp", [](const httplib::Request &, httplib::Response &res) {
		res.status = 200;
	});

	if (!server->bind_to_port(host, port)) {
		server.reset();
		return false;
	}
	running.store(true);
	thread = std::thread([this]() {
		server->listen_after_bind();
		running.store(false);
	});
	return true;
}

void McpServer::stop() {
	if (server) {
		server->stop();
	}
	if (thread.joinable()) {
		thread.join();
	}
	server.reset();
	running.store(false);

	// Fail any calls still waiting.
	std::lock_guard<std::mutex> lock(jobs_mutex);
	for (auto &job : jobs) {
		job->promise.set_value({ json{ { "error", "server stopped" } }, true });
	}
	jobs.clear();
	for (auto &d : deferred) {
		d.second->promise.set_value({ json{ { "error", "server stopped" } }, true });
	}
	deferred.clear();
}

json McpServer::handle_rpc(const json &req, bool &is_notification) {
	is_notification = !req.contains("id");
	const json id = req.value("id", json(nullptr));
	const std::string method = req.value("method", "");
	const json params = req.value("params", json::object());

	auto ok = [&](json result) {
		return json{ { "jsonrpc", "2.0" }, { "id", id }, { "result", std::move(result) } };
	};
	auto fail = [&](int code, const std::string &msg) {
		return json{ { "jsonrpc", "2.0" }, { "id", id }, { "error", { { "code", code }, { "message", msg } } } };
	};

	if (is_notification) {
		return json();
	}

	if (method == "initialize") {
		return ok({
				{ "protocolVersion", params.value("protocolVersion", DEFAULT_PROTOCOL_VERSION) },
				{ "capabilities", { { "tools", json::object() } } },
				{ "serverInfo", { { "name", "wordspace" }, { "version", version() } } },
				{ "instructions", get_instructions() },
		});
	}
	if (method == "ping") {
		return ok(json::object());
	}
	if (method == "tools/list") {
		std::lock_guard<std::mutex> lock(tools_mutex);
		return ok({ { "tools", tools } });
	}
	if (method == "tools/call") {
		const std::string name = params.value("name", "");
		const json args = params.value("arguments", json::object());
		ToolResult r = call_on_main_thread(name, args);
		json content = r.content;
		if (!content.is_array()) {
			const std::string text = r.value.is_string() ? r.value.get<std::string>() : r.value.dump();
			content = json::array({ { { "type", "text" }, { "text", text } } });
		}
		return ok({
				{ "content", content },
				{ "isError", r.is_error },
		});
	}
	return fail(-32601, "Method not found: " + method);
}

ToolResult McpServer::call_on_main_thread(const std::string &name, const json &args) {
	auto job = std::make_shared<ToolJob>();
	job->name = name;
	job->args = args;
	std::future<ToolResult> fut = job->promise.get_future();
	{
		std::lock_guard<std::mutex> lock(jobs_mutex);
		jobs.push_back(job);
	}
	if (fut.wait_for(std::chrono::seconds(10)) != std::future_status::ready &&
			(!job->deferred.load() || fut.wait_for(std::chrono::seconds(170)) != std::future_status::ready)) {
		return { json{ { "error", "timed out waiting for the game's main thread" } }, true };
	}
	return fut.get();
}

void McpServer::drain(const std::function<ToolResult(const std::string &, const json &)> &handler) {
	std::deque<std::shared_ptr<ToolJob>> pending;
	{
		std::lock_guard<std::mutex> lock(jobs_mutex);
		pending.swap(jobs);
	}
	for (auto &job : pending) {
		ToolResult r;
		try {
			r = handler(job->name, job->args);
		} catch (const std::exception &e) {
			r = { json{ { "error", e.what() } }, true };
		}
		if (r.defer_token != 0) {
			job->deferred.store(true);
			deferred[r.defer_token] = job;
			continue;
		}
		job->promise.set_value(std::move(r));
	}
}

void McpServer::complete(uint64_t token, ToolResult result) {
	auto it = deferred.find(token);
	if (it == deferred.end()) {
		return;
	}
	result.defer_token = 0;
	it->second->promise.set_value(std::move(result));
	deferred.erase(it);
}

void McpServer::set_instructions(const std::string &text) {
	std::lock_guard<std::mutex> lock(tools_mutex);
	instructions = text;
}

std::string McpServer::get_instructions() {
	std::lock_guard<std::mutex> lock(tools_mutex);
	return instructions;
}

} // namespace wordspace
