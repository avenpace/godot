/**************************************************************************/
/*  clawku_screen_pass.h                                                  */
/**************************************************************************/

#pragma once

#include "core/os/mutex.h"
#include "scene/resources/compositor.h"

// A full-screen pass whose pixel function the agent writes in GLSL (Clawku fork; every build, so a saved scene that
// carries one also runs in an exported game).
//
// The code defines `vec4 screen_pass(vec2 uv)`. It may call `scene_color(uv)` (the picture so far, linear, any place
// on screen), `scene_depth_m(uv)` (metres from the camera), `view_position(uv)` (metres, camera space), and read
// `pixel` (one pixel in UV), `time` (seconds) and `p0`..`p3` (four free vec4 numbers). It runs as a compute pass on
// the renderer's own colour buffer, after transparent surfaces and before tone mapping.
//
// The code may also define `vec4 coarse_pass(vec2 uv)` for the soft part of the picture. It runs first at half
// width and height, with `pixel` the size of one coarse pixel. In `screen_pass`, `coarse(uv)` blends the four
// nearest coarse pixels, giving less weight to those at a different distance from the camera.
//
// Needs a RenderingDevice renderer with a 16-bit float colour buffer (Forward+); elsewhere it does nothing and
// `get_status()` says so.
class ClawkuScreenPass : public CompositorEffect {
	GDCLASS(ClawkuScreenPass, CompositorEffect);

	String code;
	Vector4 params[4];
	double fixed_time = -1.0;

	mutable Mutex mutex; // code, params and status cross from the main thread to the render thread
	bool dirty = true;
	Dictionary status;

	// Render thread only.
	RID shader;
	RID pipeline;
	RID coarse_shader;
	RID coarse_pipeline;
	RID copy_shader;
	RID copy_pipeline;
	RID sampler;
	RID depth_sampler; // depth is read unfiltered
	RID camera_buffer; // where the camera stands and how it is turned, in the world

	void _rebuild();
	static void _free_rids(RID p_shader, RID p_coarse_shader, RID p_copy_shader, RID p_sampler, RID p_depth_sampler, RID p_camera_buffer);

protected:
	static void _bind_methods();
	virtual void _call_render_callback(int p_effect_callback_type, const RenderData *p_render_data) override;

public:
	// The full-size shader with the agent's code in it.
	static String wrap(const String &p_code);
	// Compile with the renderer's own compiler: {ok, line, message}. The line is counted in the agent's code.
	static Dictionary check(const String &p_code);

	void set_code(const String &p_code);
	String get_code() const;
	void set_param(int p_index, const Vector4 &p_value);
	Vector4 get_param(int p_index) const;
	void set_fixed_time(double p_seconds);
	double get_fixed_time() const;
	// {ok, line, message, coarse, ran, skipped}: what happened the last time the pass was built or drawn.
	Dictionary get_status() const;

	ClawkuScreenPass();
	~ClawkuScreenPass();
};
