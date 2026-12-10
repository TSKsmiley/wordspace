#include "tts.h"

#include <httplib.h>
#include <nlohmann/json.hpp>

#include <cerrno>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <sys/wait.h>
#include <unistd.h>

namespace wordspace {

PiperVoice::~PiperVoice() {
	stop();
}

bool PiperVoice::start(const std::string &piper, const std::string &model, std::string &error) {
	piper_path = piper;
	model_path = model;
	if (access(model.c_str(), R_OK) != 0) {
		error = "voice model not found: " + model;
		return false;
	}
	// The voice's sample rate is in the .onnx.json file next to the model.
	std::ifstream cfg(model + ".json");
	if (cfg) {
		nlohmann::json j = nlohmann::json::parse(cfg, nullptr, false);
		if (j.is_object() && j.contains("audio") && j["audio"].is_object()) {
			rate = j["audio"].value("sample_rate", 22050);
		}
	}
	return spawn(error);
}

bool PiperVoice::spawn(std::string &error) {
	int in_pipe[2], out_pipe[2], exec_err[2];
	if (pipe2(in_pipe, O_CLOEXEC) != 0 || pipe2(out_pipe, O_CLOEXEC) != 0 || pipe2(exec_err, O_CLOEXEC) != 0) {
		error = std::string("pipe failed: ") + strerror(errno);
		return false;
	}
	std::vector<std::string> args = { piper_path, "-m", model_path, "--output-raw" };
	std::vector<char *> argv;
	for (std::string &a : args) {
		argv.push_back(a.data());
	}
	argv.push_back(nullptr);

	pid_t child = fork();
	if (child < 0) {
		error = std::string("fork failed: ") + strerror(errno);
		return false;
	}
	if (child == 0) {
		dup2(in_pipe[0], STDIN_FILENO);
		dup2(out_pipe[1], STDOUT_FILENO);
		int devnull = open("/dev/null", O_WRONLY);
		if (devnull >= 0) {
			dup2(devnull, STDERR_FILENO);
		}
		execvp(argv[0], argv.data());
		int e = errno;
		(void)!write(exec_err[1], &e, sizeof(e));
		_exit(127);
	}
	close(in_pipe[0]);
	close(out_pipe[1]);
	close(exec_err[1]);
	int e = 0;
	ssize_t n = read(exec_err[0], &e, sizeof(e));
	close(exec_err[0]);
	if (n == (ssize_t)sizeof(e)) {
		waitpid(child, nullptr, 0);
		close(in_pipe[1]);
		close(out_pipe[0]);
		error = "could not run " + piper_path + ": " + strerror(e);
		return false;
	}
	pid = child;
	in_fd = in_pipe[1];
	running.store(true);
	int gen = ++generation;
	reader = std::thread(&PiperVoice::read_loop, this, out_pipe[0], gen);
	return true;
}

void PiperVoice::read_loop(int fd, int gen) {
	std::vector<char> buf(8192);
	char carry = 0;
	bool has_carry = false;
	while (true) {
		ssize_t n = read(fd, buf.data(), buf.size());
		if (n <= 0) {
			if (n < 0 && errno == EINTR) {
				continue;
			}
			break;
		}
		std::lock_guard<std::mutex> lock(mutex);
		if (gen != generation.load()) {
			continue; // interrupted: drop audio from the old process
		}
		size_t i = 0;
		if (has_carry) {
			unsigned char lo = (unsigned char)carry, hi = (unsigned char)buf[0];
			pcm.push_back((int16_t)(lo | (hi << 8)));
			has_carry = false;
			i = 1;
		}
		for (; i + 1 < (size_t)n; i += 2) {
			unsigned char lo = (unsigned char)buf[i], hi = (unsigned char)buf[i + 1];
			pcm.push_back((int16_t)(lo | (hi << 8)));
		}
		if (i < (size_t)n) {
			carry = buf[i];
			has_carry = true;
		}
	}
	close(fd);
}

void PiperVoice::kill_child() {
	if (in_fd >= 0) {
		close(in_fd);
		in_fd = -1;
	}
	if (pid > 0) {
		kill(pid, SIGTERM);
		waitpid(pid, nullptr, 0);
		pid = -1;
	}
	if (reader.joinable()) {
		reader.join();
	}
}

void PiperVoice::stop() {
	running.store(false);
	generation++;
	kill_child();
}

void PiperVoice::say(const std::string &text) {
	if (in_fd < 0) {
		return;
	}
	for (const std::string &s : speakable_sentences(text)) {
		said_any = true;
		std::string line = s + "\n";
		const char *p = line.c_str();
		size_t left = line.size();
		while (left > 0) {
			ssize_t n = write(in_fd, p, left);
			if (n < 0) {
				if (errno == EINTR) {
					continue;
				}
				return; // piper died; is_running stays true until restart, audio just stops
			}
			p += n;
			left -= (size_t)n;
		}
	}
}

void PiperVoice::interrupt() {
	{
		std::lock_guard<std::mutex> lock(mutex);
		pcm.clear();
		read_pos = 0;
	}
	if (!said_any) {
		return; // nothing was said since the last restart, so nothing can still arrive
	}
	said_any = false;
	if (!running.load()) {
		return;
	}
	generation++;
	kill_child();
	std::string error;
	if (!spawn(error)) {
		running.store(false);
	}
}

size_t PiperVoice::take(std::vector<float> &out, size_t max_samples) {
	std::lock_guard<std::mutex> lock(mutex);
	size_t n = std::min(max_samples, pcm.size() - read_pos);
	out.resize(n);
	for (size_t i = 0; i < n; i++) {
		out[i] = pcm[read_pos + i] / 32768.0f;
	}
	read_pos += n;
	if (read_pos == pcm.size()) {
		pcm.clear();
		read_pos = 0;
	}
	return n;
}


HttpVoice::~HttpVoice() {
	stop();
}

bool HttpVoice::start(const std::string &url, const std::string &voice, int p_rate, std::string &error) {
	std::string u = url;
	if (u.rfind("http://", 0) == 0) {
		u = u.substr(7);
	}
	size_t colon = u.find(':');
	host = colon == std::string::npos ? u : u.substr(0, colon);
	port = colon == std::string::npos ? 80 : std::atoi(u.c_str() + colon + 1);
	voice_name = voice;
	rate = p_rate;
	httplib::Client cli(host, port);
	cli.set_connection_timeout(0, 300000);
	cli.set_read_timeout(2, 0);
	auto res = cli.Get("/v1/models");
	if (!res) {
		error = "no speech server at " + url;
		return false;
	}
	quit = false;
	worker = std::thread(&HttpVoice::worker_loop, this);
	return true;
}

void HttpVoice::stop() {
	{
		std::lock_guard<std::mutex> lock(mutex);
		quit = true;
		queue.clear();
	}
	generation++;
	cv.notify_all();
	if (worker.joinable()) {
		worker.join();
	}
}

void HttpVoice::say(const std::string &text) {
	{
		std::lock_guard<std::mutex> lock(mutex);
		for (const std::string &s : speakable_sentences(text)) {
			queue.push_back(s);
		}
	}
	cv.notify_all();
}

void HttpVoice::interrupt() {
	std::lock_guard<std::mutex> lock(mutex);
	queue.clear();
	pcm.clear();
	read_pos = 0;
	odd = false;
	generation++; // the running request sees this and aborts
}

void HttpVoice::worker_loop() {
	httplib::Client cli(host, port);
	cli.set_connection_timeout(1, 0);
	cli.set_read_timeout(30, 0);
	while (true) {
		std::string sentence;
		int gen;
		{
			std::unique_lock<std::mutex> lock(mutex);
			cv.wait(lock, [this] { return quit || !queue.empty(); });
			if (quit) {
				return;
			}
			sentence = queue.front();
			queue.pop_front();
			gen = generation.load();
		}
		nlohmann::json body = { { "model", "kokoro" }, { "input", sentence }, { "voice", voice_name }, { "response_format", "pcm" }, { "stream", true } };
		httplib::Request req;
		req.method = "POST";
		req.path = "/v1/audio/speech";
		req.body = body.dump();
		req.set_header("Content-Type", "application/json");
		req.content_receiver = [this, gen](const char *data, size_t n, uint64_t, uint64_t) {
			std::lock_guard<std::mutex> lock(mutex);
			if (gen != generation.load() || quit) {
				return false; // interrupted
			}
			size_t i = 0;
			if (odd && n > 0) {
				pcm.push_back((int16_t)((unsigned char)odd_byte | ((unsigned char)data[0] << 8)));
				odd = false;
				i = 1;
			}
			for (; i + 1 < n; i += 2) {
				pcm.push_back((int16_t)((unsigned char)data[i] | ((unsigned char)data[i + 1] << 8)));
			}
			if (i < n) {
				odd = true;
				odd_byte = data[i];
			}
			return true;
		};
		cli.send(req);
	}
}

size_t HttpVoice::take(std::vector<float> &out, size_t max_samples) {
	std::lock_guard<std::mutex> lock(mutex);
	size_t n = std::min(max_samples, pcm.size() - read_pos);
	out.resize(n);
	for (size_t i = 0; i < n; i++) {
		out[i] = pcm[read_pos + i] / 32768.0f;
	}
	read_pos += n;
	if (read_pos == pcm.size()) {
		pcm.clear();
		read_pos = 0;
	}
	return n;
}

std::vector<std::string> speakable_sentences(const std::string &text) {
	// Drop code blocks, inline code markers and markdown emphasis/headers; the
	// reply is meant to be heard, not read.
	std::string clean;
	bool in_fence = false;
	size_t i = 0;
	while (i < text.size()) {
		if (text.compare(i, 3, "```") == 0) {
			in_fence = !in_fence;
			i += 3;
			continue;
		}
		char c = text[i++];
		if (in_fence || c == '*' || c == '`' || c == '#' || c == '_') {
			continue;
		}
		clean += (c == '\n' || c == '\t') ? ' ' : c;
	}
	std::vector<std::string> out;
	std::string cur;
	for (size_t k = 0; k < clean.size(); k++) {
		char c = clean[k];
		cur += c;
		bool end = (c == '.' || c == '!' || c == '?') && (k + 1 == clean.size() || clean[k + 1] == ' ');
		if (end || k + 1 == clean.size()) {
			size_t a = cur.find_first_not_of(' ');
			if (a != std::string::npos) {
				out.push_back(cur.substr(a));
			}
			cur.clear();
		}
	}
	return out;
}

} // namespace wordspace
