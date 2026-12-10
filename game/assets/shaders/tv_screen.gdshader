// TV screen: retro sunset with a scrolling neon grid. Made by Claude live in the
// user's VR session (2026-12-10), kept as the TV prefab's screen.
// Power animations (driven by PrefabTV): CRT style squeezes the picture to a
// line and a dot (power_x, power_y, flash); smart-TV style zooms and fades
// (zoom) and shows a spinning logo ring while starting (logo).
shader_type spatial;
render_mode unshaded;

uniform float power_x = 1.0;
uniform float power_y = 1.0;
uniform float flash = 0.0;
uniform float brightness = 1.0;
uniform float zoom = 1.0;
uniform float logo = 0.0;

void fragment() {
	vec2 c = (UV - 0.5) / max(zoom, 0.001);
	vec2 s = vec2(max(power_x, 0.001), max(power_y, 0.001));
	vec2 suv = c / s + 0.5;
	float inside = step(abs(c.x), 0.5 * power_x) * step(abs(c.y), 0.5 * power_y);
	vec2 uv = vec2(suv.x, 1.0 - suv.y);
	vec2 p = vec2((uv.x - 0.5) * 1.765, uv.y - 0.42);
	vec3 col;
	if (p.y > 0.0) {
		vec3 top = vec3(0.05, 0.02, 0.15);
		vec3 bot = vec3(0.9, 0.25, 0.45);
		col = mix(bot, top, pow(clamp(p.y / 0.58, 0.0, 1.0), 0.6));
		vec2 sp = floor(uv * vec2(160.0, 90.0));
		float h = fract(sin(dot(sp, vec2(12.9898, 78.233))) * 43758.5453);
		float tw = 0.5 + 0.5 * sin(TIME * 3.0 + h * 40.0);
		col += vec3(step(0.992, h) * tw * smoothstep(0.15, 0.45, p.y));
		vec2 sc = vec2(0.0, 0.16);
		float r = 0.22;
		float d = length(p - sc);
		float sun = smoothstep(r, r - 0.005, d);
		float sy = (p.y - sc.y) / r;
		float w = clamp((0.2 - sy) * 0.45, 0.0, 0.6);
		float band = fract(p.y * 22.0 + TIME * 0.6);
		sun *= 1.0 - step(band, w);
		vec3 sun_col = mix(vec3(1.0, 0.2, 0.5), vec3(1.0, 0.85, 0.2), clamp(sy * 0.5 + 0.5, 0.0, 1.0));
		col += vec3(1.0, 0.3, 0.5) * 0.3 * exp(-max(d - r, 0.0) * 10.0) * (1.0 - sun);
		col = mix(col, sun_col, sun);
		float m = 0.06 + 0.04 * sin(p.x * 6.0 + 1.0) + 0.025 * sin(p.x * 17.0 + 2.0) + 0.01 * sin(p.x * 41.0);
		m *= smoothstep(0.15, 0.6, abs(p.x));
		if (p.y < m) {
			col = mix(vec3(0.05, 0.0, 0.1), vec3(0.3, 0.06, 0.3), p.y / max(m, 0.001));
		}
	} else {
		float z = 0.12 / (-p.y + 0.005);
		vec2 g = vec2(p.x * z, z + TIME * 1.5);
		vec2 dist = abs(fract(g + 0.5) - 0.5);
		vec2 fw = fwidth(g) * 1.2 + 0.001;
		float l = max(1.0 - smoothstep(0.0, fw.x, dist.x), 1.0 - smoothstep(0.0, fw.y, dist.y));
		float fade = clamp(-p.y * 6.0, 0.0, 1.0);
		col = vec3(0.04, 0.0, 0.08) + vec3(1.0, 0.2, 0.8) * l * (0.3 + 0.7 * fade);
		col += vec3(0.9, 0.25, 0.45) * exp(p.y * 30.0) * 0.6;
	}
	col = mix(col, vec3(1.0), flash);
	vec3 off_col = vec3(0.015, 0.02, 0.03);
	vec2 outside = max(abs(c) - 0.5 * vec2(power_x, power_y), vec2(0.0));
	float halo = flash * brightness * exp(-length(outside * vec2(1.765, 1.0)) * 35.0) * 0.6;
	off_col += vec3(0.8, 0.9, 1.0) * halo;
	vec3 screen = mix(off_col, col, inside * brightness);
	// Smart-TV start-up logo: a spinning arc on black.
	vec2 q = (UV - 0.5) * vec2(1.765, 1.0);
	float rd = length(q);
	float ang = atan(q.y, q.x) / 6.28318 + 0.5;
	float arc = step(fract(ang - TIME * 0.9), 0.7) * smoothstep(0.014, 0.004, abs(rd - 0.09));
	float dot_c = smoothstep(0.02, 0.012, rd);
	vec3 logo_col = vec3(0.01) + vec3(0.35, 0.6, 1.0) * arc + vec3(0.9) * dot_c * 0.6;
	ALBEDO = mix(screen, logo_col, logo);
}
