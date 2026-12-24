// Runs Claude Code as a long-lived headless child process:
//   claude -p --input-format stream-json --output-format stream-json ...
// User messages go to its stdin as JSON lines; its events come back on stdout
// as JSON lines, read on a background thread and handed to the main thread.
#pragma once

#include <sys/types.h>

#include <atomic>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace wordspace {

class ClaudeSession {
public:
	~ClaudeSession();

	// args: everything after the program name. Returns false and fills error on failure.
	bool start(const std::string &program, const std::vector<std::string> &args,
			const std::string &working_dir, std::string &error);
	// Closes stdin and waits up to a second for a clean end; p_now ends it right away
	// (whatever it was doing is lost). Blocks until the process is gone.
	void stop(bool p_now = false);
	bool is_running() const { return running.load(); }

	// Sends one user turn. text is plain text; it is wrapped as a stream-json user message.
	bool send_user_text(const std::string &text);

	// Lines from stdout (JSON events) and stderr since the last call.
	std::vector<std::string> take_stdout_lines();
	std::vector<std::string> take_stderr_lines();

private:
	void reader_loop(int fd, bool is_stderr);

	pid_t pid = -1;
	int stdin_fd = -1;
	int stdout_fd = -1;
	int stderr_fd = -1;
	std::atomic<bool> running{ false };
	std::thread out_thread;
	std::thread err_thread;

	std::mutex lines_mutex;
	std::deque<std::string> out_lines;
	std::deque<std::string> err_lines;
	std::mutex write_mutex;
};

} // namespace wordspace
