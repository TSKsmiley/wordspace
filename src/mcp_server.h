// MCP server (Streamable HTTP transport, JSON responses only) on localhost.
// Runs on its own thread. Tool calls are queued and executed on the Godot
// main thread, because the scene tree is not thread-safe.
#pragma once

#include <nlohmann/json.hpp>

#include <atomic>
#include <deque>
#include <functional>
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
};

struct ToolJob {
	std::string name;
	nlohmann::json args;
	std::promise<ToolResult> promise;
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

private:
	nlohmann::json handle_rpc(const nlohmann::json &req, bool &is_notification);
	ToolResult call_on_main_thread(const std::string &name, const nlohmann::json &args);

	std::unique_ptr<httplib::Server> server;
	std::thread thread;
	std::atomic<bool> running{ false };

	std::mutex tools_mutex;
	nlohmann::json tools = nlohmann::json::array();

	std::mutex jobs_mutex;
	std::deque<std::shared_ptr<ToolJob>> jobs;
};

} // namespace wordspace
