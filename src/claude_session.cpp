#include "claude_session.h"

#include <nlohmann/json.hpp>

#include <cerrno>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

namespace wordspace {

ClaudeSession::~ClaudeSession() {
	stop();
}

bool ClaudeSession::start(const std::string &program, const std::vector<std::string> &args,
		const std::string &working_dir, std::string &error) {
	if (running.load()) {
		return true;
	}

	int in_pipe[2], out_pipe[2], err_pipe[2];
	if (pipe2(in_pipe, O_CLOEXEC) != 0 || pipe2(out_pipe, O_CLOEXEC) != 0 || pipe2(err_pipe, O_CLOEXEC) != 0) {
		error = std::string("pipe failed: ") + strerror(errno);
		return false;
	}

	// Build argv before fork: only async-signal-safe calls are allowed in the child.
	std::vector<char *> argv;
	argv.push_back(const_cast<char *>(program.c_str()));
	for (const std::string &a : args) {
		argv.push_back(const_cast<char *>(a.c_str()));
	}
	argv.push_back(nullptr);

	// Error pipe: the child writes errno here if exec fails.
	int exec_err[2];
	if (pipe2(exec_err, O_CLOEXEC) != 0) {
		error = std::string("pipe failed: ") + strerror(errno);
		return false;
	}

	pid_t child = fork();
	if (child < 0) {
		error = std::string("fork failed: ") + strerror(errno);
		return false;
	}
	if (child == 0) {
		dup2(in_pipe[0], STDIN_FILENO);
		dup2(out_pipe[1], STDOUT_FILENO);
		dup2(err_pipe[1], STDERR_FILENO);
		if (!working_dir.empty() && chdir(working_dir.c_str()) != 0) {
			int e = errno;
			(void)!write(exec_err[1], &e, sizeof(e));
			_exit(127);
		}
		execvp(argv[0], argv.data());
		int e = errno;
		(void)!write(exec_err[1], &e, sizeof(e));
		_exit(127);
	}

	close(in_pipe[0]);
	close(out_pipe[1]);
	close(err_pipe[1]);
	close(exec_err[1]);

	int child_errno = 0;
	ssize_t n = read(exec_err[0], &child_errno, sizeof(child_errno));
	close(exec_err[0]);
	if (n == sizeof(child_errno)) {
		error = "could not start " + program + ": " + strerror(child_errno);
		close(in_pipe[1]);
		close(out_pipe[0]);
		close(err_pipe[0]);
		waitpid(child, nullptr, 0);
		return false;
	}

	pid = child;
	stdin_fd = in_pipe[1];
	stdout_fd = out_pipe[0];
	stderr_fd = err_pipe[0];
	running.store(true);
	out_thread = std::thread(&ClaudeSession::reader_loop, this, stdout_fd, false);
	err_thread = std::thread(&ClaudeSession::reader_loop, this, stderr_fd, true);
	return true;
}

void ClaudeSession::stop(bool p_now) {
	if (stdin_fd >= 0) {
		close(stdin_fd); // EOF ends a stream-json session cleanly
		stdin_fd = -1;
	}
	auto gone_within = [this](int p_ms) {
		for (int waited = 0; pid > 0 && waited < p_ms; waited += 50) {
			if (waitpid(pid, nullptr, WNOHANG) == pid) {
				pid = -1;
				break;
			}
			usleep(50 * 1000);
		}
		return pid <= 0;
	};
	// Give it a moment, then make sure it is gone.
	if (pid > 0 && (p_now || !gone_within(1000))) {
		kill(pid, SIGTERM);
		if (!gone_within(3000)) {
			kill(pid, SIGKILL);
			waitpid(pid, nullptr, 0);
			pid = -1;
		}
	}
	if (out_thread.joinable()) {
		out_thread.join();
	}
	if (err_thread.joinable()) {
		err_thread.join();
	}
	if (stdout_fd >= 0) {
		close(stdout_fd);
		stdout_fd = -1;
	}
	if (stderr_fd >= 0) {
		close(stderr_fd);
		stderr_fd = -1;
	}
	running.store(false);
}

bool ClaudeSession::send_user_text(const std::string &text) {
	if (!running.load() || stdin_fd < 0) {
		return false;
	}
	nlohmann::json msg = {
		{ "type", "user" },
		{ "message", { { "role", "user" }, { "content", nlohmann::json::array({ { { "type", "text" }, { "text", text } } }) } } },
	};
	std::string line = msg.dump() + "\n";
	std::lock_guard<std::mutex> lock(write_mutex);
	size_t off = 0;
	while (off < line.size()) {
		ssize_t w = write(stdin_fd, line.data() + off, line.size() - off);
		if (w < 0) {
			if (errno == EINTR) {
				continue;
			}
			return false;
		}
		off += (size_t)w;
	}
	return true;
}

void ClaudeSession::reader_loop(int fd, bool is_stderr) {
	std::string buf;
	char chunk[4096];
	while (true) {
		ssize_t n = read(fd, chunk, sizeof(chunk));
		if (n < 0 && errno == EINTR) {
			continue;
		}
		if (n <= 0) {
			break;
		}
		buf.append(chunk, (size_t)n);
		size_t pos;
		while ((pos = buf.find('\n')) != std::string::npos) {
			std::string line = buf.substr(0, pos);
			buf.erase(0, pos + 1);
			if (line.empty()) {
				continue;
			}
			std::lock_guard<std::mutex> lock(lines_mutex);
			(is_stderr ? err_lines : out_lines).push_back(std::move(line));
		}
	}
	if (!is_stderr) {
		running.store(false);
	}
}

std::vector<std::string> ClaudeSession::take_stdout_lines() {
	std::lock_guard<std::mutex> lock(lines_mutex);
	std::vector<std::string> v(out_lines.begin(), out_lines.end());
	out_lines.clear();
	return v;
}

std::vector<std::string> ClaudeSession::take_stderr_lines() {
	std::lock_guard<std::mutex> lock(lines_mutex);
	std::vector<std::string> v(err_lines.begin(), err_lines.end());
	err_lines.clear();
	return v;
}

} // namespace wordspace
