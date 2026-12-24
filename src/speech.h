// On-device speech to text with whisper.cpp, returning each word with its
// start and end time in the audio. Transcription runs on a worker thread so
// the game never waits for it.
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

struct whisper_context;

namespace wordspace {

struct Word {
	std::string text; // as spoken, trimmed, e.g. "there"
	double t0 = 0.0; // seconds from the start of the audio
	double t1 = 0.0;
};

struct Transcript {
	int request_id = 0;
	bool is_final = false;
	std::vector<Word> words;
	std::string text;
	double seconds = 0.0; // time whisper took
};

class SpeechRecognizer {
public:
	~SpeechRecognizer();

	bool load_model(const std::string &path, std::string &error);
	bool is_loaded() const { return ctx != nullptr; }

	// Queues audio (16 kHz mono float) for transcription. If a job is waiting
	// (not yet started), it is replaced. Returns false if no model is loaded.
	bool submit(int request_id, std::vector<float> pcm16k, bool is_final);
	bool is_busy() const { return busy.load(); }

	// Results finished since the last call.
	std::vector<Transcript> take_results();

	void shutdown();
	// Extra words to bias recognition towards, e.g. the names of objects in the world.
	void set_vocabulary(const std::string &words);

private:
	void worker_loop();
	Transcript run(int request_id, const std::vector<float> &pcm, bool is_final);

	whisper_context *ctx = nullptr;
	std::thread worker;
	std::mutex mutex;
	std::condition_variable cv;
	bool quit = false;
	std::string vocabulary;
	std::atomic<bool> busy{ false };

	struct Job {
		int request_id;
		std::vector<float> pcm;
		bool is_final;
	};
	std::optional<Job> pending;
	std::optional<Job> pending_final; // never replaced by a non-final job
	std::vector<Transcript> results;
};

// Removes a run of words that exactly repeats the run before it (a whisper glitch).
void remove_repeats(std::vector<Word> &words);

// "Put a sofa there, no wait, cancel": is this request taken back?
enum class Cancel {
	No,
	Drop, // a request that ends with "cancel" / "cancel that" / "never mind"
	Alone, // nothing but "cancel"
};
Cancel cancel_in_speech(const std::string &p_text);

// Helpers for audio: mono downmix plus linear resample to 16 kHz.
std::vector<float> resample_to_16k(const std::vector<float> &mono, double from_rate);

} // namespace wordspace
