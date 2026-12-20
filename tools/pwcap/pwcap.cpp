// pwcap: reads a PipeWire video node (on the Steam Frame: gamescope's) and writes raw BGRx frames
// to stdout at a fixed rate (the newest frame repeated or dropped), for ffmpeg. Developer tooling for
// tools/frame_shot.sh; not part of the app.
//
//   pwcap <node-id> <fps> [--frames N] [--out FIFO]  | ffmpeg -f rawvideo -pix_fmt bgr0 -s WxH -r fps -i - ...
//
// stderr gets "state <name>" lines and "size WxH format F" once the stream is set up.
//
// Stopping gracefully matters: gamescope (src/pipewire.cpp) crashed with an assert in destroy_buffer
// when a capture disconnected while it was copying a frame into one of the stream's buffers (issue
// #62). So on SIGINT/SIGTERM, a closed stdout or after --frames N, pwcap first deactivates the stream
// (gamescope stops sending), waits a second for any copy in flight, then disconnects, then exits.
// Stop it with SIGINT or SIGTERM, never SIGKILL, and stop ffmpeg after pwcap, not before.
//
// Build (on the PC, for the Frame; lib/ holds libpipewire-0.3.so.0 copied from the headset):
//   aarch64-linux-gnu-g++ -O2 -std=c++17 -o pwcap tools/pwcap/pwcap.cpp
//     -I/usr/include/pipewire-0.3 -I/usr/include/spa-0.2 -Llib -lpipewire-0.3 -lpthread -Wl,--allow-shlib-undefined
#include <pipewire/pipewire.h>
#include <spa/param/video/format-utils.h>
#include <spa/param/buffers.h>
#include <spa/debug/types.h>
#include <spa/param/video/type-info.h>

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <fcntl.h>
#include <unistd.h>
#include <vector>

namespace {

struct Cap {
	pw_main_loop *loop = nullptr;
	pw_stream *stream = nullptr;
	spa_hook listener{};
	spa_video_info_raw info{};
	bool have_format = false;
	std::vector<uint8_t> frame; // newest frame, packed width*4 per row
	bool have_frame = false;
	int fps = 5;
	long max_frames = -1; // --frames N
	const char *out_path = nullptr; // --out PATH (e.g. a fifo): opened once a reader is there
	int out_fd = STDOUT_FILENO;
	long written = 0;
	spa_source *tick = nullptr;
	spa_source *stop_timer = nullptr;
	int stop_stage = 0; // 0 running, 1 deactivated (waiting), 2 disconnected (waiting to quit)
};

void set_timer(Cap &c, spa_source *s, double seconds, double interval) {
	timespec v{ (time_t)seconds, (long)((seconds - (time_t)seconds) * 1e9) };
	timespec i{ (time_t)interval, (long)((interval - (time_t)interval) * 1e9) };
	pw_loop_update_timer(pw_main_loop_get_loop(c.loop), s, &v, interval > 0 ? &i : nullptr, false);
}

// Stage 1: stop the flow (no new copies on gamescope's side), stop writing, wait.
void begin_stop(Cap &c) {
	if (c.stop_stage != 0) {
		return;
	}
	c.stop_stage = 1;
	fprintf(stderr, "stopping\n");
	if (c.tick) {
		pw_loop_update_timer(pw_main_loop_get_loop(c.loop), c.tick, nullptr, nullptr, false);
	}
	if (c.stream) {
		pw_stream_set_active(c.stream, false);
	}
	set_timer(c, c.stop_timer, 1.0, 0);
}

void on_stop_timer(void *data, uint64_t) {
	Cap &c = *static_cast<Cap *>(data);
	if (c.stop_stage == 1) {
		// Stage 2: disconnect, then give the server a moment to drop the buffers before exiting.
		c.stop_stage = 2;
		if (c.stream) {
			pw_stream_disconnect(c.stream);
		}
		set_timer(c, c.stop_timer, 0.5, 0);
	} else {
		pw_main_loop_quit(c.loop);
	}
}

void on_signal(void *data, int) {
	begin_stop(*static_cast<Cap *>(data));
}

void on_tick(void *data, uint64_t) {
	Cap &c = *static_cast<Cap *>(data);
	if (c.stop_stage != 0) {
		return;
	}
	if (c.out_fd < 0) {
		// A fifo: opening it for writing would block until ffmpeg opens it, and a blocked loop can't
		// stop gracefully. Non-blocking open fails (ENXIO) until a reader is there; drop frames until then.
		int fd = open(c.out_path, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
		if (fd < 0) {
			return;
		}
		fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) & ~O_NONBLOCK);
		c.out_fd = fd;
	}
	if (!c.have_frame) {
		return;
	}
	const uint8_t *p = c.frame.data();
	size_t left = c.frame.size();
	while (left > 0) {
		ssize_t n = write(c.out_fd, p, left);
		if (n < 0 && errno == EINTR) {
			continue;
		}
		if (n <= 0) {
			fprintf(stderr, "stdout closed\n");
			begin_stop(c);
			return;
		}
		p += n;
		left -= (size_t)n;
	}
	c.written++;
	if (c.max_frames > 0 && c.written >= c.max_frames) {
		begin_stop(c);
	}
}

void on_state_changed(void *data, pw_stream_state, pw_stream_state state, const char *error) {
	fprintf(stderr, "state %s%s%s\n", pw_stream_state_as_string(state), error ? " " : "", error ? error : "");
	Cap &c = *static_cast<Cap *>(data);
	if (state == PW_STREAM_STATE_ERROR) {
		begin_stop(c);
	}
}

void on_param_changed(void *data, uint32_t id, const spa_pod *param) {
	Cap &c = *static_cast<Cap *>(data);
	if (!param || id != SPA_PARAM_Format) {
		return;
	}
	uint32_t media_type, media_subtype;
	if (spa_format_parse(param, &media_type, &media_subtype) < 0 || media_type != SPA_MEDIA_TYPE_video ||
			media_subtype != SPA_MEDIA_SUBTYPE_raw) {
		return;
	}
	if (spa_format_video_raw_parse(param, &c.info) < 0) {
		return;
	}
	c.have_format = true;
	c.frame.assign((size_t)c.info.size.width * c.info.size.height * 4, 0);
	fprintf(stderr, "size %ux%u format %u\n", c.info.size.width, c.info.size.height, (unsigned)c.info.format);

	// Ask for buffers we can read with the CPU (memfd), as many as gamescope likes.
	uint8_t buf[1024];
	spa_pod_builder b = SPA_POD_BUILDER_INIT(buf, sizeof(buf));
	const spa_pod *params[1];
	params[0] = (const spa_pod *)spa_pod_builder_add_object(&b, SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers,
			SPA_PARAM_BUFFERS_buffers, SPA_POD_CHOICE_RANGE_Int(4, 2, 8),
			SPA_PARAM_BUFFERS_blocks, SPA_POD_Int(1),
			SPA_PARAM_BUFFERS_dataType, SPA_POD_CHOICE_FLAGS_Int((1 << SPA_DATA_MemFd) | (1 << SPA_DATA_MemPtr)));
	pw_stream_update_params(c.stream, params, 1);
}

void on_process(void *data) {
	Cap &c = *static_cast<Cap *>(data);
	pw_buffer *b = pw_stream_dequeue_buffer(c.stream);
	if (!b) {
		return;
	}
	spa_buffer *sb = b->buffer;
	spa_data &d = sb->datas[0];
	if (c.have_format && c.stop_stage == 0 && d.data && d.chunk && d.chunk->size > 0) {
		const uint32_t w = c.info.size.width, h = c.info.size.height;
		const uint32_t row = w * 4;
		const int32_t stride = d.chunk->stride > 0 ? d.chunk->stride : (int32_t)row;
		const uint8_t *src = static_cast<const uint8_t *>(d.data) + d.chunk->offset;
		if ((uint64_t)stride * (h - 1) + row <= d.maxsize - d.chunk->offset) {
			for (uint32_t y = 0; y < h; y++) {
				memcpy(c.frame.data() + (size_t)y * row, src + (size_t)y * stride, row);
			}
			c.have_frame = true;
		}
	}
	pw_stream_queue_buffer(c.stream, b);
}

const pw_stream_events stream_events = [] {
	pw_stream_events e{};
	e.version = PW_VERSION_STREAM_EVENTS;
	e.state_changed = on_state_changed;
	e.param_changed = on_param_changed;
	e.process = on_process;
	return e;
}();

} // namespace

int main(int argc, char **argv) {
	if (argc == 2 && std::string(argv[1]) == "--version") {
		printf("pwcap 2 (graceful stop)\n"); // tools/frame_shot.sh refuses older builds
		return 0;
	}
	if (argc < 3) {
		fprintf(stderr, "usage: pwcap <node-id> <fps> [--frames N] [--out PATH]\n");
		return 2;
	}
	Cap c;
	uint32_t node = (uint32_t)strtoul(argv[1], nullptr, 10);
	c.fps = atoi(argv[2]);
	if (c.fps < 1 || c.fps > 120) {
		fprintf(stderr, "fps must be 1-120\n");
		return 2;
	}
	for (int i = 3; i + 1 < argc; i++) {
		if (std::string(argv[i]) == "--frames") {
			c.max_frames = atol(argv[++i]);
		} else if (std::string(argv[i]) == "--out") {
			c.out_path = argv[++i];
			c.out_fd = -1;
		}
	}
	signal(SIGPIPE, SIG_IGN); // a closed stdout is noticed by write() and stops gracefully

	pw_init(&argc, &argv);
	c.loop = pw_main_loop_new(nullptr);
	pw_loop *loop = pw_main_loop_get_loop(c.loop);
	pw_loop_add_signal(loop, SIGINT, on_signal, &c);
	pw_loop_add_signal(loop, SIGTERM, on_signal, &c);
	pw_loop_add_signal(loop, SIGHUP, on_signal, &c);
	c.stop_timer = pw_loop_add_timer(loop, on_stop_timer, &c);
	c.tick = pw_loop_add_timer(loop, on_tick, &c);
	set_timer(c, c.tick, 1.0 / c.fps, 1.0 / c.fps);

	c.stream = pw_stream_new_simple(loop, "wordspace-pwcap",
			pw_properties_new(PW_KEY_MEDIA_TYPE, "Video", PW_KEY_MEDIA_CATEGORY, "Capture", PW_KEY_MEDIA_ROLE, "Screen", nullptr),
			&stream_events, &c);

	uint8_t buf[1024];
	spa_pod_builder b = SPA_POD_BUILDER_INIT(buf, sizeof(buf));
	spa_rectangle def_size = SPA_RECTANGLE(1920, 1080), min_size = SPA_RECTANGLE(1, 1), max_size = SPA_RECTANGLE(8192, 8192);
	spa_fraction def_rate = SPA_FRACTION(30, 1), min_rate = SPA_FRACTION(0, 1), max_rate = SPA_FRACTION(1000, 1);
	const spa_pod *params[1];
	params[0] = (const spa_pod *)spa_pod_builder_add_object(&b, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat,
			SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_video),
			SPA_FORMAT_mediaSubtype, SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw),
			SPA_FORMAT_VIDEO_format, SPA_POD_CHOICE_ENUM_Id(3, SPA_VIDEO_FORMAT_BGRx, SPA_VIDEO_FORMAT_BGRx, SPA_VIDEO_FORMAT_BGRA),
			SPA_FORMAT_VIDEO_size, SPA_POD_CHOICE_RANGE_Rectangle(&def_size, &min_size, &max_size),
			SPA_FORMAT_VIDEO_framerate, SPA_POD_CHOICE_RANGE_Fraction(&def_rate, &min_rate, &max_rate));

	if (pw_stream_connect(c.stream, PW_DIRECTION_INPUT, node,
				(pw_stream_flags)(PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS), params, 1) < 0) {
		fprintf(stderr, "could not connect to node %u\n", node);
		return 1;
	}
	pw_main_loop_run(c.loop);

	if (c.out_fd < 0 && c.out_path) {
		// Nobody opened the fifo while we ran: a reader waiting to open it now gets end-of-file.
		c.out_fd = open(c.out_path, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
	}
	if (c.out_fd >= 0 && c.out_fd != STDOUT_FILENO) {
		close(c.out_fd);
	}

	pw_stream_destroy(c.stream);
	pw_main_loop_destroy(c.loop);
	pw_deinit();
	fprintf(stderr, "stopped after %ld frames\n", c.written);
	return 0;
}
