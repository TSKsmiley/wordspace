// MCP server (Streamable HTTP transport, JSON responses only) on localhost.
// Runs on its own thread. Tool calls are queued and executed on the Godot
// main thread, because the scene tree is not thread-safe.
#pragma once

#include <nlohmann/json.hpp>

#include <atomic>
#include <deque>
#include <functional>
#include <map>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace httplib {
class Server;
}

namespace wordspace {

struct ToolResult {
	nlohmann::json value;
	bool is_error = false;
	// Optional MCP content blocks (e.g. an image) sent instead of `value` as text.
	nlohmann::json content = nullptr;
	// Non-zero: the answer isn't ready yet (e.g. a screenshot that needs a frame to
	// render). The caller later passes the token and the real result to complete().
	uint64_t defer_token = 0;
};

struct ToolJob {
	std::string name;
	nlohmann::json args;
	std::promise<ToolResult> promise;
	std::atomic<bool> deferred{ false }; // answered later (screenshot, download): wait longer
};

class McpServer {
public:
	McpServer();
	~McpServer();

	// tools: JSON array of {name, description, inputSchema}
	void set_tools(nlohmann::json tools);
	bool start(const std::string &host, int port);
	void stop();
	bool is_running() const { return running.load(); }

	// Call from the main thread each frame. Runs queued tool calls.
	void drain(const std::function<ToolResult(const std::string &, const nlohmann::json &)> &handler);
	// Main thread: answers a call whose handler returned a defer_token.
	void complete(uint64_t token, ToolResult result);
	// Text Claude Code adds to its system prompt for this server.
	void set_instructions(const std::string &text);

private:
	nlohmann::json handle_rpc(const nlohmann::json &req, bool &is_notification);
	std::string get_instructions();
	ToolResult call_on_main_thread(const std::string &name, const nlohmann::json &args);

	std::unique_ptr<httplib::Server> server;
	std::thread thread;
	std::atomic<bool> running{ false };

	std::mutex tools_mutex;
	nlohmann::json tools = nlohmann::json::array();

	std::mutex jobs_mutex;
	std::deque<std::shared_ptr<ToolJob>> jobs;
	std::map<uint64_t, std::shared_ptr<ToolJob>> deferred; // main thread only
	std::string instructions = "Tools for seeing and changing the Wordspace VR world. Units are metres, Y is up.";
};

} // namespace wordspace
