#include "speech.h"

#include <whisper.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <thread>

namespace wordspace {

SpeechRecognizer::~SpeechRecognizer() {
	shutdown();
}

bool SpeechRecognizer::load_model(const std::string &path, std::string &error) {
	if (ctx) {
		return true;
	}
	whisper_context_params cparams = whisper_context_default_params();
#if WORDSPACE_GPU_SPEECH
	cparams.use_gpu = true; // Vulkan
#else
	cparams.use_gpu = false;
#endif
	ctx = whisper_init_from_file_with_params(path.c_str(), cparams);
	if (!ctx) {
		error = "could not load whisper model at " + path;
		return false;
	}
	quit = false;
	worker = std::thread(&SpeechRecognizer::worker_loop, this);
	// Warm-up pass on silence: the first GPU pass compiles shaders and can take
	// seconds, so do it now instead of on the user's first command.
	submit(-1, std::vector<float>(16000, 0.0f), false);
	return true;
}

void SpeechRecognizer::shutdown() {
	{
		std::lock_guard<std::mutex> lock(mutex);
		quit = true;
	}
	cv.notify_all();
	if (worker.joinable()) {
		worker.join();
	}
	if (ctx) {
		whisper_free(ctx);
		ctx = nullptr;
	}
}

bool SpeechRecognizer::submit(int request_id, std::vector<float> pcm16k, bool is_final) {
	if (!ctx) {
		return false;
	}
	{
		std::lock_guard<std::mutex> lock(mutex);
		Job job{ request_id, std::move(pcm16k), is_final };
		if (is_final) {
			pending_final = std::move(job);
			pending.reset(); // a live pass for the same audio is no longer useful
		} else {
			pending = std::move(job);
		}
	}
	cv.notify_one();
	return true;
}

std::vector<Transcript> SpeechRecognizer::take_results() {
	std::lock_guard<std::mutex> lock(mutex);
	std::vector<Transcript> out;
	out.swap(results);
	return out;
}

void SpeechRecognizer::worker_loop() {
	while (true) {
		Job job;
		{
			std::unique_lock<std::mutex> lock(mutex);
			cv.wait(lock, [this] { return quit || pending_final || pending; });
			if (quit) {
				return;
			}
			if (pending_final) {
				job = std::move(*pending_final);
				pending_final.reset();
			} else {
				job = std::move(*pending);
				pending.reset();
			}
			busy.store(true);
		}
		Transcript t = run(job.request_id, job.pcm, job.is_final);
		{
			std::lock_guard<std::mutex> lock(mutex);
			results.push_back(std::move(t));
			busy.store(false);
		}
	}
}

static std::string trim_word(const std::string &s) {
	size_t a = 0, b = s.size();
	while (a < b && std::isspace((unsigned char)s[a])) {
		a++;
	}
	while (b > a && std::isspace((unsigned char)s[b - 1])) {
		b--;
	}
	return s.substr(a, b - a);
}

Transcript SpeechRecognizer::run(int request_id, const std::vector<float> &pcm, bool is_final) {
	Transcript out;
	out.request_id = request_id;
	out.is_final = is_final;

	// whisper needs at least ~1 s of audio; pad short clips with silence.
	std::vector<float> audio = pcm;
	if (audio.size() < 16000 + 1600) {
		audio.resize(16000 + 1600, 0.0f);
	}

	whisper_full_params p = whisper_full_default_params(WHISPER_SAMPLING_GREEDY);
	p.print_progress = false;
	p.print_realtime = false;
	p.print_timestamps = false;
	p.print_special = false;
	p.translate = false;
	p.language = "en";
	p.no_context = true;
	p.single_segment = false;
	p.n_threads = std::max(1, std::min(8, (int)std::thread::hardware_concurrency() / 2));
	// Bias recognition towards the short spoken commands this app gets, so
	// "there" is not heard as "air".
	p.initial_prompt = "Put a cube there. Move this here. Make that one red. Put these over there.";
	// Only encode as much of the 30 s window as the clip needs (50 frames per second).
	// This makes short commands several times faster.
	p.audio_ctx = std::min(1500, (int)(audio.size() / 16000.0 * 50.0) + 128);
	// One segment per word, with timestamps.
	p.token_timestamps = true;
	p.max_len = 1;
	p.split_on_word = true;

	auto start = std::chrono::steady_clock::now();
	if (whisper_full(ctx, p, audio.data(), (int)audio.size()) != 0) {
		return out;
	}
	out.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();

	const int n = whisper_full_n_segments(ctx);
	for (int i = 0; i < n; i++) {
		std::string text = trim_word(whisper_full_get_segment_text(ctx, i));
		if (text.empty() || text[0] == '[' || text[0] == '(') {
			continue; // [BLANK_AUDIO], (music) and similar
		}
		Word w;
		w.text = text;
		w.t0 = whisper_full_get_segment_t0(ctx, i) * 0.01; // 10 ms units
		w.t1 = whisper_full_get_segment_t1(ctx, i) * 0.01;
		if (!out.text.empty()) {
			out.text += " ";
		}
		out.text += text;
		out.words.push_back(std::move(w));
	}
	return out;
}

std::vector<float> resample_to_16k(const std::vector<float> &mono, double from_rate) {
	if (mono.empty() || from_rate <= 0.0) {
		return {};
	}
	const double ratio = from_rate / 16000.0;
	const size_t out_len = (size_t)((double)mono.size() / ratio);
	std::vector<float> out(out_len);
	for (size_t i = 0; i < out_len; i++) {
		double src = (double)i * ratio;
		size_t i0 = (size_t)src;
		size_t i1 = std::min(i0 + 1, mono.size() - 1);
		double f = src - (double)i0;
		out[i] = (float)((1.0 - f) * mono[i0] + f * mono[i1]);
	}
	return out;
}

} // namespace wordspace
