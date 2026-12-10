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

namespace wordspace {

class PiperVoice {
public:
	~PiperVoice();

	// Starts piper. Returns false (with a reason) if it or the voice is missing.
	bool start(const std::string &piper, const std::string &model, std::string &error);
	void stop();
	bool is_running() const { return running.load(); }
	int sample_rate() const { return rate; }

	// Queues text to be spoken. Sentences are split so speech starts sooner.
	void say(const std::string &text);
	// Stops talking now: drops queued audio and restarts piper so any sentence it
	// is still working on is dropped too.
	void interrupt();
	// Moves up to max_samples of ready audio into out (as -1..1 floats).
	size_t take(std::vector<float> &out, size_t max_samples);
	bool has_audio();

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

// Splits text into sentences for speaking, skipping markdown symbols and code.
std::vector<std::string> speakable_sentences(const std::string &text);

} // namespace wordspace
