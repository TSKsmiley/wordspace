#include "speech.h"

#include <cmath>
#include <initializer_list>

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
	// Warm-up passes: the first GPU passes compile shaders and can take seconds,
	// so do them now instead of on the user's first command. Pure silence skips
	// most of the decoder, so use a quiet buzz the decoder has to work on, at two
	// clip lengths (each length is its own encoder shape).
	for (float seconds : { 1.2f, 3.0f }) {
		std::vector<float> buzz((size_t)(16000 * seconds));
		for (size_t i = 0; i < buzz.size(); i++) {
			buzz[i] = 0.05f * std::sin(i * 0.12f) * std::sin(i * 0.0009f);
		}
		submit(-1, buzz, seconds > 2.0f); // one final and one live job, so neither replaces the other
	}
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
	const double spoken_seconds = pcm.size() / 16000.0;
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
	std::string prompt = "Put a cube there. Move this here. Make that one red. Put these over there. "
						 "A sofa, a rug, a lamp, a coffee table and a TV. Continue. New world. Worlds. Tutorial. "
						 "Turn foveated rendering off. Disable foveation.";
	{
		std::lock_guard<std::mutex> lock(mutex);
		if (!vocabulary.empty()) {
			prompt += " " + vocabulary; // names of things in the world right now
		}
	}
	p.initial_prompt = prompt.c_str();
	// Only encode as much of the 30 s window as the clip needs (50 frames per second).
	// This makes short commands several times faster.
	p.audio_ctx = std::min(1500, (int)(audio.size() / 16000.0 * 50.0) + 128);
	// One segment per word, with timestamps.
	p.token_timestamps = true;
	p.max_len = 1;
	p.split_on_word = true;
	// No temperature fallback. When whisper decides a pass "failed" (often because
	// it repeated itself) it decodes the whole clip again at higher temperatures,
	// which is what turned a 0.1 s pass into 5.7 s. We clean up repeats ourselves.
	p.temperature_inc = 0.0f;
	// Cap the tokens per pass at a generous rate for the clip's length. A pass that
	// starts repeating itself ("Put an arm to. Put an...") otherwise decodes up to
	// ~220 tokens, which was the 1.6 s live pass.
	p.max_tokens = (int)(spoken_seconds * 8.0) + 8;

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
		if (w.t0 > spoken_seconds + 0.1) {
			continue; // "heard" in the silence padding after the clip: made up
		}
		out.words.push_back(std::move(w));
	}
	remove_repeats(out.words);
	out.text.clear();
	for (const Word &w : out.words) {
		if (!out.text.empty()) {
			out.text += " ";
		}
		out.text += w.text;
	}
	return out;
}

static std::string norm_word(const std::string &s) {
	std::string o;
	for (char c : s) {
		if (std::isalnum((unsigned char)c) || c == '\'') {
			o += (char)std::tolower((unsigned char)c);
		}
	}
	return o;
}

void SpeechRecognizer::set_vocabulary(const std::string &words) {
	std::lock_guard<std::mutex> lock(mutex);
	vocabulary = words.substr(0, 400);
}

Cancel cancel_in_speech(const std::string &p_text) {
	std::vector<std::string> w;
	std::string cur;
	for (char c : p_text + " ") {
		if (std::isalnum((unsigned char)c)) {
			cur += (char)std::tolower((unsigned char)c);
		} else if (c != '\'' && !cur.empty()) {
			w.push_back(cur);
			cur.clear();
		}
	}
	auto drop_last = [&](std::initializer_list<const char *> p_any) {
		for (const char *a : p_any) {
			if (!w.empty() && w.back() == a) {
				w.pop_back();
				return true;
			}
		}
		return false;
	};
	drop_last({ "please" });
	std::vector<std::string> all = w;
	drop_last({ "that", "this", "it" });
	bool cancelled = drop_last({ "cancel" });
	if (!cancelled) {
		w = all;
		cancelled = drop_last({ "nevermind" });
		if (!cancelled && drop_last({ "mind" })) {
			cancelled = drop_last({ "never" });
		}
	}
	if (!cancelled) {
		return Cancel::No;
	}
	// "a button that says cancel", "between OK and cancel", "don't cancel": the word itself, not a wish to stop.
	static const char *part_of_request[] = { "say", "says", "saying", "said", "called", "named", "labeled", "labelled", "label",
		"reads", "reading", "read", "titled", "text", "word", "button", "a", "the", "and", "or", "to", "with", "dont", "not", "for", "as" };
	for (const char *p : part_of_request) {
		if (!w.empty() && w.back() == p) {
			return Cancel::No;
		}
	}
	while (drop_last({ "no", "wait", "oh", "actually", "uh", "um", "just", "okay", "ok", "sorry", "please", "cancel", "stop", "hey", "claude" })) {
	}
	return w.empty() ? Cancel::Alone : Cancel::Drop;
}

void remove_repeats(std::vector<Word> &words) {
	// whisper sometimes says a sentence twice ("What can you do? What can you do?").
	// Drop a run of 2 or more words that exactly repeats the run just before it.
	bool changed = true;
	while (changed) {
		changed = false;
		const int n = (int)words.size();
		for (int len = n / 2; len >= 2 && !changed; len--) {
			for (int start = 0; start + 2 * len <= n; start++) {
				bool same = true;
				for (int k = 0; k < len && same; k++) {
					same = norm_word(words[start + k].text) == norm_word(words[start + len + k].text);
				}
				if (same) {
					words.erase(words.begin() + start + len, words.begin() + start + 2 * len);
					changed = true;
					break;
				}
			}
		}
	}
	// It also repeats the start of a sentence at the very end, cut off where the user let go:
	// "give me a car. Give me a". Drop a trailing run of 3 or more words that copies an earlier
	// run ending at most 3 words before it.
	const int n = (int)words.size();
	for (int m = n / 2; m >= 3; m--) {
		const int tail = n - m;
		for (int s = std::max(0, tail - m - 3); s + m <= tail; s++) {
			bool same = true;
			for (int k = 0; k < m && same; k++) {
				same = norm_word(words[s + k].text) == norm_word(words[tail + k].text);
			}
			if (same) {
				words.erase(words.begin() + tail, words.end());
				return;
			}
		}
	}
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
