/**************************************************************************/
/*  clawku_screen_pass.cpp                                                */
/**************************************************************************/

#include "clawku_screen_pass.h"

#include "core/object/callable_mp.h"
#include "core/object/class_db.h"
#include "core/os/os.h"
#include "core/string/char_utils.h"
#include "servers/rendering/renderer_rd/storage_rd/render_scene_buffers_rd.h"
#include "servers/rendering/renderer_rd/uniform_set_cache_rd.h"
#include "servers/rendering/rendering_device.h"
#include "servers/rendering/rendering_server.h"
#include "servers/rendering/storage/render_data.h"
#include "servers/rendering/storage/render_scene_data.h"

namespace {

const char *PASS_HEAD = R"(#version 450
layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;
layout(rgba16f, set = 0, binding = 0) uniform restrict writeonly image2D clawku_out;
layout(set = 0, binding = 1) uniform sampler2D clawku_color;
layout(set = 0, binding = 2) uniform sampler2D clawku_depth;
layout(push_constant, std430) uniform ClawkuParams {
	vec2 u_size;
	float u_time;
	float u_pad;
	vec4 u_proj;
	vec4 u_lens;
	vec4 u_p0;
	vec4 u_p1;
	vec4 u_p2;
	vec4 u_p3;
} clawku;
layout(set = 0, binding = 3, std140) uniform ClawkuCamera {
	vec4 right;
	vec4 up;
	vec4 back;
	vec4 at;
} clawku_camera;
#define pixel (1.0 / clawku.u_size)
#define time clawku.u_time
#define p0 clawku.u_p0
#define p1 clawku.u_p1
#define p2 clawku.u_p2
#define p3 clawku.u_p3
vec4 scene_color(vec2 uv) {
	return textureLod(clawku_color, clamp(uv, vec2(0.0), vec2(1.0)), 0.0);
}
float scene_depth_m(vec2 uv) {
	float d = textureLod(clawku_depth, clamp(uv, vec2(0.0), vec2(1.0)), 0.0).r;
	return clawku.u_proj.x / (clawku.u_proj.y * d + clawku.u_proj.z);
}
vec3 view_position(vec2 uv) {
	float m = scene_depth_m(uv);
	return vec3((uv.x * 2.0 - 1.0) * m * clawku.u_lens.x, (1.0 - uv.y * 2.0) * m * clawku.u_lens.y, -m);
}
vec3 camera_position() {
	return clawku_camera.at.xyz;
}
vec3 world_direction(vec3 v) {
	return clawku_camera.right.xyz * v.x + clawku_camera.up.xyz * v.y + clawku_camera.back.xyz * v.z;
}
vec3 world_ray(vec2 uv) {
	return normalize(world_direction(vec3((uv.x * 2.0 - 1.0) * clawku.u_lens.x, (1.0 - uv.y * 2.0) * clawku.u_lens.y, -1.0)));
}
vec3 world_position(vec2 uv) {
	return camera_position() + world_direction(view_position(uv));
}
vec4 coarse(vec2 uv);
)";

const char *COARSE_STUB = R"(
vec4 coarse(vec2 uv) {
	return vec4(0.0);
}
)";

const char *COARSE_SAMPLE = R"(
layout(set = 0, binding = 4) uniform sampler2D clawku_coarse;
vec4 coarse(vec2 uv) {
	ivec2 size = textureSize(clawku_coarse, 0);
	vec2 pos = uv * vec2(size) - 0.5;
	ivec2 base = ivec2(floor(pos));
	vec2 f = fract(pos);
	// Cap the distance so two samples of sky agree even at an infinite far plane.
	float d = min(scene_depth_m(uv), 1e6);
	vec4 sum = vec4(0.0);
	float weights = 0.0;
	for (int y = 0; y < 2; y++) {
		for (int x = 0; x < 2; x++) {
			ivec2 at = clamp(base + ivec2(x, y), ivec2(0), size - 1);
			float di = min(scene_depth_m((vec2(at) + 0.5) / vec2(size)), 1e6);
			float w = (x == 0 ? 1.0 - f.x : f.x) * (y == 0 ? 1.0 - f.y : f.y);
			w /= 0.02 + abs(di - d) / max(d, 0.001);
			sum += w * texelFetch(clawku_coarse, at, 0);
			weights += w;
		}
	}
	return sum / weights;
}
)";

const char *PASS_TAIL = R"(
void main() {
	ivec2 at = ivec2(gl_GlobalInvocationID.xy);
	if (at.x >= int(clawku.u_size.x) || at.y >= int(clawku.u_size.y)) {
		return;
	}
	imageStore(clawku_out, at, $pass((vec2(at) + 0.5) / clawku.u_size) + clawku_camera.at * 0.0);
}
)";

const char *COPY_SOURCE = R"(#version 450
layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;
layout(rgba16f, set = 0, binding = 0) uniform restrict writeonly image2D clawku_out;
layout(set = 0, binding = 1) uniform sampler2D clawku_color;
layout(push_constant, std430) uniform ClawkuParams {
	vec2 u_size;
	vec2 u_pad;
} clawku;
void main() {
	ivec2 at = ivec2(gl_GlobalInvocationID.xy);
	if (at.x >= int(clawku.u_size.x) || at.y >= int(clawku.u_size.y)) {
		return;
	}
	imageStore(clawku_out, at, texelFetch(clawku_color, at, 0));
}
)";

struct PassConstants {
	float size[2];
	float time;
	float pad;
	float proj[4];
	float lens[4];
	float p[16];
};

struct CopyConstants {
	float size[2];
	float pad[2];
};

String next_token(const String &p_code, int &r_at) {
	const char32_t *s = p_code.get_data();
	while (r_at < p_code.length()) {
		if (is_whitespace(s[r_at])) {
			r_at++;
		} else if (s[r_at] == '/' && s[r_at + 1] == '/') {
			while (s[r_at] && !is_linebreak(s[r_at])) {
				r_at++;
			}
		} else if (s[r_at] == '/' && s[r_at + 1] == '*') {
			const int end = p_code.find("*/", r_at + 2);
			r_at = end < 0 ? p_code.length() : end + 2;
		} else {
			const int start = r_at++;
			if (is_ascii_identifier_char(s[start])) {
				while (is_ascii_identifier_char(s[r_at])) {
					r_at++;
				}
			}
			return p_code.substr(start, r_at - start);
		}
	}
	return String();
}

bool defines_coarse_pass(const String &p_code) {
	if (!p_code.contains("coarse_pass")) {
		return false;
	}
	int at = 0;
	while (at < p_code.length()) {
		if (next_token(p_code, at) != "coarse_pass" || next_token(p_code, at) != "(") {
			continue;
		}
		// A call or a prototype has no body after the closing parenthesis.
		int depth = 1;
		while (depth && at < p_code.length()) {
			const String token = next_token(p_code, at);
			if (token == "(") {
				depth++;
			} else if (token == ")") {
				depth--;
			}
		}
		if (next_token(p_code, at) == "{") {
			return true;
		}
	}
	return false;
}

String wrap_pass(const String &p_code, bool p_sample_coarse, const char *p_function) {
	// Count compiler errors from the first line of the agent's code.
	return String(PASS_HEAD) + (p_sample_coarse ? COARSE_SAMPLE : COARSE_STUB) + "#line 1\n" + p_code + String(PASS_TAIL).replace("$pass", p_function);
}

// "ERROR: 0:12: 'x' : undeclared identifier" -> line 12 and the text after it.
void read_compiler_error(const String &p_error, Dictionary &r_out) {
	int line = 0;
	String message = p_error.strip_edges();
	const PackedStringArray lines = p_error.split("\n", false);
	for (const String &l : lines) {
		const int at = l.find("ERROR: ");
		if (at < 0) {
			continue;
		}
		const PackedStringArray parts = l.substr(at + 7).split(":", true, 2);
		if (parts.size() == 3 && parts[1].strip_edges().is_valid_int()) {
			line = parts[1].strip_edges().to_int();
			message = parts[2].strip_edges();
			break;
		}
	}
	r_out["line"] = line;
	r_out["message"] = message;
}

bool compile_passes(RenderingDevice *p_rd, const String &p_code, bool p_has_coarse, RenderingDevice::ShaderStageSPIRVData &r_full, RenderingDevice::ShaderStageSPIRVData &r_coarse, Dictionary &r_result) {
	auto compile = [&](const String &p_source, RenderingDevice::ShaderStageSPIRVData &r_stage) {
		String error;
		r_stage.shader_stage = RenderingDevice::SHADER_STAGE_COMPUTE;
		r_stage.spirv = p_rd->shader_compile_spirv_from_source(RenderingDevice::SHADER_STAGE_COMPUTE, p_source, RenderingDevice::SHADER_LANGUAGE_GLSL, &error, false);
		if (r_stage.spirv.is_empty() || !error.is_empty()) {
			read_compiler_error(error.is_empty() ? String("The compiler produced nothing.") : error, r_result);
			return false;
		}
		return true;
	};
	if (p_has_coarse && !compile(wrap_pass(p_code, false, "coarse_pass"), r_coarse)) {
		return false;
	}
	return compile(wrap_pass(p_code, p_has_coarse, "screen_pass"), r_full);
}

} // namespace

String ClawkuScreenPass::wrap(const String &p_code) {
	return wrap_pass(p_code, defines_coarse_pass(p_code), "screen_pass");
}

Dictionary ClawkuScreenPass::check(const String &p_code) {
	Dictionary out;
	out["ok"] = false;
	out["line"] = 0;
	RenderingDevice *rd = RenderingDevice::get_singleton();
	if (!rd) {
		out["message"] = "This renderer has no RenderingDevice (Compatibility or no renderer): a screen pass needs Forward+.";
		out["skipped"] = true;
		return out;
	}
	RenderingDevice::ShaderStageSPIRVData full_stage, coarse_stage;
	if (!compile_passes(rd, p_code, defines_coarse_pass(p_code), full_stage, coarse_stage, out)) {
		return out;
	}
	out["ok"] = true;
	out["message"] = String();
	return out;
}

void ClawkuScreenPass::_free_rids(RID p_shader, RID p_coarse_shader, RID p_copy_shader, RID p_sampler, RID p_depth_sampler, RID p_camera_buffer) {
	RenderingDevice *rd = RenderingDevice::get_singleton();
	if (!rd) {
		return;
	}
	// Freeing a shader frees the pipelines made from it.
	if (p_shader.is_valid()) {
		rd->free_rid(p_shader);
	}
	if (p_coarse_shader.is_valid()) {
		rd->free_rid(p_coarse_shader);
	}
	if (p_copy_shader.is_valid()) {
		rd->free_rid(p_copy_shader);
	}
	if (p_sampler.is_valid()) {
		rd->free_rid(p_sampler);
	}
	if (p_depth_sampler.is_valid()) {
		rd->free_rid(p_depth_sampler);
	}
	if (p_camera_buffer.is_valid()) {
		rd->free_rid(p_camera_buffer);
	}
}

void ClawkuScreenPass::_rebuild() {
	RenderingDevice *rd = RenderingDevice::get_singleton();
	String source;
	{
		MutexLock lock(mutex);
		source = code;
		dirty = false;
	}
	if (shader.is_valid()) {
		rd->free_rid(shader);
		shader = RID();
		pipeline = RID();
	}
	if (coarse_shader.is_valid()) {
		rd->free_rid(coarse_shader);
		coarse_shader = RID();
		coarse_pipeline = RID();
	}
	const bool has_coarse = defines_coarse_pass(source);
	Dictionary result;
	result["ok"] = false;
	result["line"] = 0;
	result["ran"] = false;
	result["coarse"] = has_coarse;
	RenderingDevice::ShaderStageSPIRVData full_stage, coarse_stage;
	if (source.strip_edges().is_empty()) {
		result["message"] = "No code.";
	} else if (compile_passes(rd, source, has_coarse, full_stage, coarse_stage, result)) {
		if (has_coarse) {
			coarse_shader = rd->shader_create_from_spirv({ coarse_stage }, "ClawkuScreenPassCoarse");
			if (coarse_shader.is_valid()) {
				coarse_pipeline = rd->compute_pipeline_create(coarse_shader);
			}
		}
		if (!has_coarse || coarse_pipeline.is_valid()) {
			shader = rd->shader_create_from_spirv({ full_stage }, "ClawkuScreenPass");
			if (shader.is_valid()) {
				pipeline = rd->compute_pipeline_create(shader);
			}
		}
		result["ok"] = pipeline.is_valid();
		result["message"] = pipeline.is_valid() ? String() : String("The renderer refused the compiled pass.");
	}
	if (!copy_shader.is_valid()) {
		String error;
		RenderingDevice::ShaderStageSPIRVData stage;
		stage.shader_stage = RenderingDevice::SHADER_STAGE_COMPUTE;
		stage.spirv = rd->shader_compile_spirv_from_source(RenderingDevice::SHADER_STAGE_COMPUTE, COPY_SOURCE, RenderingDevice::SHADER_LANGUAGE_GLSL, &error, true);
		if (!stage.spirv.is_empty()) {
			copy_shader = rd->shader_create_from_spirv({ stage }, "ClawkuScreenPassCopy");
			if (copy_shader.is_valid()) {
				copy_pipeline = rd->compute_pipeline_create(copy_shader);
			}
		}
		RenderingDevice::SamplerState state;
		state.mag_filter = RenderingDevice::SAMPLER_FILTER_LINEAR;
		state.min_filter = RenderingDevice::SAMPLER_FILTER_LINEAR;
		sampler = rd->sampler_create(state);
		depth_sampler = rd->sampler_create(RenderingDevice::SamplerState());
		camera_buffer = rd->uniform_buffer_create(sizeof(float) * 16);
	}
	MutexLock lock(mutex);
	status = result;
}

void ClawkuScreenPass::_call_render_callback(int p_effect_callback_type, const RenderData *p_render_data) {
	RenderingDevice *rd = RenderingDevice::get_singleton();
	if (!rd || !p_render_data) {
		return;
	}
	bool rebuild;
	Vector4 values[4];
	double seconds;
	{
		MutexLock lock(mutex);
		rebuild = dirty;
		for (int i = 0; i < 4; i++) {
			values[i] = params[i];
		}
		seconds = fixed_time;
	}
	if (rebuild) {
		_rebuild();
	}
	if (!pipeline.is_valid() || !copy_pipeline.is_valid()) {
		return;
	}
	Ref<RenderSceneBuffersRD> buffers = p_render_data->get_render_scene_buffers();
	RenderSceneData *scene_data = p_render_data->get_render_scene_data();
	if (buffers.is_null() || !scene_data || !buffers->has_internal_texture()) {
		return;
	}
	if (buffers->get_base_data_format() != RenderingDevice::DATA_FORMAT_R16G16B16A16_SFLOAT) {
		MutexLock lock(mutex);
		status["skipped"] = "The colour buffer is not 16-bit float on this renderer (use Forward+).";
		return;
	}
	const Size2i size = buffers->get_internal_size();
	if (size.x <= 0 || size.y <= 0) {
		return;
	}
	static const StringName context("clawku_screen_pass");
	static const StringName work_name("work");
	if (!buffers->has_texture(context, work_name)) {
		buffers->create_texture(context, work_name, RenderingDevice::DATA_FORMAT_R16G16B16A16_SFLOAT, RenderingDevice::TEXTURE_USAGE_SAMPLING_BIT | RenderingDevice::TEXTURE_USAGE_STORAGE_BIT);
	}
	static const StringName coarse_name("coarse");
	Size2i coarse_size;
	if (coarse_pipeline.is_valid()) {
		coarse_size = Size2i((size.x + 1) / 2, (size.y + 1) / 2);
		if (!buffers->has_texture(context, coarse_name)) {
			buffers->create_texture(context, coarse_name, RenderingDevice::DATA_FORMAT_R16G16B16A16_SFLOAT, RenderingDevice::TEXTURE_USAGE_SAMPLING_BIT | RenderingDevice::TEXTURE_USAGE_STORAGE_BIT, RenderingDevice::TEXTURE_SAMPLES_1, coarse_size, 0, 1, true);
		}
	}
	const Projection projection = scene_data->get_cam_projection();
	PassConstants constants;
	constants.size[0] = size.x;
	constants.size[1] = size.y;
	constants.time = seconds >= 0.0 ? float(seconds) : float(double(OS::get_singleton()->get_ticks_msec()) / 1000.0);
	constants.pad = 0.0f;
	// Distance from the depth buffer. The buffer holds reversed depth (1 at the near plane, 0 far away); the
	// projection handed to effects may be in that convention already or in the camera's own, so its convention is
	// measured, not assumed: depth is a / distance + b in the projection's terms, and scale and shift take a buffer
	// value into those terms.
	const real_t r1 = 1.0;
	const real_t r2 = 2.0;
	const Vector4 c1 = projection.xform(Vector4(0, 0, -r1, 1));
	const Vector4 c2 = projection.xform(Vector4(0, 0, -r2, 1));
	const real_t d1 = c1.z / c1.w;
	const real_t d2 = c2.z / c2.w;
	const real_t a = (d1 - d2) / (1.0 / r1 - 1.0 / r2);
	const real_t b = d1 - a / r1;
	real_t scale = 1.0, shift = 0.0; // depth falling with distance: the projection is already reversed, like the buffer
	if (a < 0.0) { // depth rising with distance: the camera's own projection, -1 near to 1 far
		scale = -2.0;
		shift = 1.0;
	}
	constants.proj[0] = a;
	constants.proj[1] = scale;
	constants.proj[2] = shift - b;
	constants.proj[3] = 0.0f;
	constants.lens[0] = 1.0f / Math::abs(projection.columns[0][0]);
	constants.lens[1] = 1.0f / Math::abs(projection.columns[1][1]);
	constants.lens[2] = 0.0f;
	constants.lens[3] = 0.0f;
	for (int i = 0; i < 4; i++) {
		constants.p[i * 4 + 0] = values[i].x;
		constants.p[i * 4 + 1] = values[i].y;
		constants.p[i * 4 + 2] = values[i].z;
		constants.p[i * 4 + 3] = values[i].w;
	}
	// Where the camera stands and how it is turned (its right, up and back directions), for passes that cast rays
	// into the world.
	const Transform3D camera = scene_data->get_cam_transform();
	float camera_values[16];
	for (int i = 0; i < 3; i++) {
		const Vector3 axis = camera.basis.get_column(i);
		camera_values[i * 4 + 0] = axis.x;
		camera_values[i * 4 + 1] = axis.y;
		camera_values[i * 4 + 2] = axis.z;
		camera_values[i * 4 + 3] = 0.0f;
	}
	camera_values[12] = camera.origin.x;
	camera_values[13] = camera.origin.y;
	camera_values[14] = camera.origin.z;
	camera_values[15] = 1.0f;
	if (!camera_buffer.is_valid()) {
		return;
	}
	rd->buffer_update(camera_buffer, 0, sizeof(camera_values), camera_values);
	CopyConstants copy_constants;
	copy_constants.size[0] = size.x;
	copy_constants.size[1] = size.y;
	copy_constants.pad[0] = 0.0f;
	copy_constants.pad[1] = 0.0f;
	const uint32_t groups_x = (size.x + 7) / 8;
	const uint32_t groups_y = (size.y + 7) / 8;
	UniformSetCacheRD *cache = UniformSetCacheRD::get_singleton();

	rd->draw_command_begin_label("Clawku screen pass");
	for (uint32_t view = 0; view < buffers->get_view_count(); view++) {
		const RID color = buffers->get_internal_texture(view);
		const RID depth = buffers->get_depth_texture(view);
		const RID work = buffers->get_texture_slice(context, work_name, view, 0);

		RenderingDevice::Uniform u_work(RenderingDevice::UNIFORM_TYPE_IMAGE, 0, work);
		RenderingDevice::Uniform u_color(RenderingDevice::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 1, Vector<RID>({ sampler, color }));
		RenderingDevice::Uniform u_depth(RenderingDevice::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 2, Vector<RID>({ depth_sampler, depth }));
		RenderingDevice::Uniform u_camera(RenderingDevice::UNIFORM_TYPE_UNIFORM_BUFFER, 3, camera_buffer);
		RID full_set;
		if (coarse_pipeline.is_valid()) {
			const RID coarse = buffers->get_texture_slice(context, coarse_name, view, 0);
			RenderingDevice::Uniform u_coarse_out(RenderingDevice::UNIFORM_TYPE_IMAGE, 0, coarse);
			PassConstants coarse_constants = constants;
			coarse_constants.size[0] = coarse_size.x;
			coarse_constants.size[1] = coarse_size.y;
			RenderingDevice::ComputeListID coarse_list = rd->compute_list_begin();
			rd->compute_list_bind_compute_pipeline(coarse_list, coarse_pipeline);
			rd->compute_list_bind_uniform_set(coarse_list, cache->get_cache(coarse_shader, 0, u_coarse_out, u_color, u_depth, u_camera), 0);
			rd->compute_list_set_push_constant(coarse_list, &coarse_constants, sizeof(PassConstants));
			rd->compute_list_dispatch(coarse_list, (coarse_size.x + 7) / 8, (coarse_size.y + 7) / 8, 1);
			rd->compute_list_end();

			RenderingDevice::Uniform u_coarse(RenderingDevice::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 4, Vector<RID>({ sampler, coarse }));
			full_set = cache->get_cache(shader, 0, u_work, u_color, u_depth, u_camera, u_coarse);
		} else {
			full_set = cache->get_cache(shader, 0, u_work, u_color, u_depth, u_camera);
		}

		// The agent's function reads the picture and writes the work texture...
		RenderingDevice::ComputeListID list = rd->compute_list_begin();
		rd->compute_list_bind_compute_pipeline(list, pipeline);
		rd->compute_list_bind_uniform_set(list, full_set, 0);
		rd->compute_list_set_push_constant(list, &constants, sizeof(PassConstants));
		rd->compute_list_dispatch(list, groups_x, groups_y, 1);
		rd->compute_list_end();

		// ...and the work texture goes back into the picture.
		RenderingDevice::Uniform u_out(RenderingDevice::UNIFORM_TYPE_IMAGE, 0, color);
		RenderingDevice::Uniform u_in(RenderingDevice::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 1, Vector<RID>({ sampler, work }));
		list = rd->compute_list_begin();
		rd->compute_list_bind_compute_pipeline(list, copy_pipeline);
		rd->compute_list_bind_uniform_set(list, cache->get_cache(copy_shader, 0, u_out, u_in), 0);
		rd->compute_list_set_push_constant(list, &copy_constants, sizeof(CopyConstants));
		rd->compute_list_dispatch(list, groups_x, groups_y, 1);
		rd->compute_list_end();
	}
	rd->draw_command_end_label();

	MutexLock lock(mutex);
	status["ran"] = true;
}

void ClawkuScreenPass::set_code(const String &p_code) {
	MutexLock lock(mutex);
	code = p_code;
	dirty = true;
}

String ClawkuScreenPass::get_code() const {
	MutexLock lock(mutex);
	return code;
}

void ClawkuScreenPass::set_param(int p_index, const Vector4 &p_value) {
	ERR_FAIL_INDEX(p_index, 4);
	MutexLock lock(mutex);
	params[p_index] = p_value;
}

Vector4 ClawkuScreenPass::get_param(int p_index) const {
	ERR_FAIL_INDEX_V(p_index, 4, Vector4());
	MutexLock lock(mutex);
	return params[p_index];
}

void ClawkuScreenPass::set_fixed_time(double p_seconds) {
	MutexLock lock(mutex);
	fixed_time = p_seconds;
}

double ClawkuScreenPass::get_fixed_time() const {
	MutexLock lock(mutex);
	return fixed_time;
}

Dictionary ClawkuScreenPass::get_status() const {
	MutexLock lock(mutex);
	return status.duplicate();
}

void ClawkuScreenPass::_bind_methods() {
	ClassDB::bind_static_method("ClawkuScreenPass", D_METHOD("check", "code"), &ClawkuScreenPass::check);
	ClassDB::bind_static_method("ClawkuScreenPass", D_METHOD("wrap", "code"), &ClawkuScreenPass::wrap);
	ClassDB::bind_method(D_METHOD("set_code", "code"), &ClawkuScreenPass::set_code);
	ClassDB::bind_method(D_METHOD("get_code"), &ClawkuScreenPass::get_code);
	ClassDB::bind_method(D_METHOD("set_param", "index", "value"), &ClawkuScreenPass::set_param);
	ClassDB::bind_method(D_METHOD("get_param", "index"), &ClawkuScreenPass::get_param);
	ClassDB::bind_method(D_METHOD("set_fixed_time", "seconds"), &ClawkuScreenPass::set_fixed_time);
	ClassDB::bind_method(D_METHOD("get_fixed_time"), &ClawkuScreenPass::get_fixed_time);
	ClassDB::bind_method(D_METHOD("get_status"), &ClawkuScreenPass::get_status);
	ADD_PROPERTY(PropertyInfo(Variant::STRING, "code", PROPERTY_HINT_MULTILINE_TEXT), "set_code", "get_code");
	ADD_PROPERTYI(PropertyInfo(Variant::VECTOR4, "p0"), "set_param", "get_param", 0);
	ADD_PROPERTYI(PropertyInfo(Variant::VECTOR4, "p1"), "set_param", "get_param", 1);
	ADD_PROPERTYI(PropertyInfo(Variant::VECTOR4, "p2"), "set_param", "get_param", 2);
	ADD_PROPERTYI(PropertyInfo(Variant::VECTOR4, "p3"), "set_param", "get_param", 3);
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "fixed_time"), "set_fixed_time", "get_fixed_time");
}

ClawkuScreenPass::ClawkuScreenPass() {
	status["coarse"] = false;
	set_effect_callback_type(EFFECT_CALLBACK_TYPE_POST_TRANSPARENT);
	// The pass reads the picture's distances. With none of the engine's own effects on (no occlusion, no bounced
	// light), the renderer gave it an empty distance buffer and every pixel read as sky; asking for the normal and
	// roughness buffer makes the renderer lay the distances down first, as those effects do.
	set_needs_normal_roughness(true);
}

ClawkuScreenPass::~ClawkuScreenPass() {
	if (shader.is_valid() || coarse_shader.is_valid() || copy_shader.is_valid() || sampler.is_valid()) {
		RenderingServer::get_singleton()->call_on_render_thread(callable_mp_static(&ClawkuScreenPass::_free_rids).bind(shader, coarse_shader, copy_shader, sampler, depth_sampler, camera_buffer));
	}
}
