// Text to speech: Claude's replies are spoken aloud with piper (a fast local
// neural voice). piper runs as one long-lived child process: we write one
// sentence per line to its stdin and it streams raw 16-bit mono PCM back on
// stdout, which a reader thread collects. The main thread moves the samples
// into an AudioStreamGenerator, so nothing here blocks a frame.
#pragma once

#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <condition_variable>
#include <deque>

namespace wordspace {

// A voice: text in, 16-bit mono PCM out, never blocking the caller.
class Voice {
public:
	virtual ~Voice() = default;
	virtual void stop() = 0;
	virtual int sample_rate() const = 0;
	// Queues text to be spoken. Sentences are split so speech starts sooner.
	virtual void say(const std::string &text) = 0;
	// Stops talking now and drops anything not yet spoken.
	virtual void interrupt() = 0;
	// Moves up to max_samples of ready audio into out (as -1..1 floats).
	virtual size_t take(std::vector<float> &out, size_t max_samples) = 0;
	virtual std::string describe() const = 0;
};

// "Performance voice": piper, a light neural voice that runs on the CPU.
class PiperVoice : public Voice {
public:
	~PiperVoice() override;

	// Starts piper. Returns false (with a reason) if it or the voice is missing.
	bool start(const std::string &piper, const std::string &model, std::string &error);
	void stop() override;
	bool is_running() const { return running.load(); }
	int sample_rate() const override { return rate; }
	void say(const std::string &text) override;
	// Also restarts piper, so a sentence it is still working on is dropped too.
	void interrupt() override;
	size_t take(std::vector<float> &out, size_t max_samples) override;
	std::string describe() const override { return "piper " + model_path; }

private:
	bool spawn(std::string &error);
	void kill_child();
	void read_loop(int fd, int generation);

	std::string piper_path, model_path;
	int rate = 22050;
	std::atomic<bool> running{ false };
	std::atomic<int> generation{ 0 };
	int pid = -1;
	int in_fd = -1;
	bool said_any = false; // main thread only
	std::thread reader;
	std::mutex mutex;
	std::vector<int16_t> pcm;
	size_t read_pos = 0;
};

// "Good voice": a local speech server with an OpenAI-style /v1/audio/speech
// endpoint that streams raw PCM, such as Kokoro-FastAPI (Kokoro-82M on the GPU).
// One worker thread sends sentences in order and streams the audio back.
class HttpVoice : public Voice {
public:
	~HttpVoice() override;
	// url like http://127.0.0.1:8880; checks the server answers before returning true.
	bool start(const std::string &url, const std::string &voice, int rate, std::string &error);
	void stop() override;
	int sample_rate() const override { return rate; }
	void say(const std::string &text) override;
	void interrupt() override;
	size_t take(std::vector<float> &out, size_t max_samples) override;
	std::string describe() const override { return "speech server " + host + ":" + std::to_string(port) + " voice " + voice_name; }

private:
	void worker_loop();

	std::string host, voice_name;
	int port = 8880;
	int rate = 24000;
	std::thread worker;
	std::mutex mutex;
	std::condition_variable cv;
	bool quit = false;
	std::deque<std::string> queue;
	std::atomic<int> generation{ 0 };
	std::vector<int16_t> pcm;
	size_t read_pos = 0;
	bool odd = false;
	char odd_byte = 0;
};

// Splits text into sentences for speaking, skipping markdown symbols and code.
std::vector<std::string> speakable_sentences(const std::string &text);

} // namespace wordspace
