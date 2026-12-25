/**************************************************************************/
/*  clawku_screen_pass.cpp                                                */
/**************************************************************************/

#include "clawku_screen_pass.h"

#include "core/object/callable_mp.h"
#include "core/object/class_db.h"
#include "core/os/os.h"
#include "servers/rendering/renderer_rd/storage_rd/render_scene_buffers_rd.h"
#include "servers/rendering/renderer_rd/uniform_set_cache_rd.h"
#include "servers/rendering/rendering_device.h"
#include "servers/rendering/rendering_server.h"
#include "servers/rendering/storage/render_data.h"
#include "servers/rendering/storage/render_scene_data.h"

namespace {

// Everything before the agent's code. `#line 1` makes the compiler count lines in the agent's code.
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
#line 1
)";

const char *PASS_TAIL = R"(
void main() {
	ivec2 at = ivec2(gl_GlobalInvocationID.xy);
	if (at.x >= int(clawku.u_size.x) || at.y >= int(clawku.u_size.y)) {
		return;
	}
	imageStore(clawku_out, at, screen_pass((vec2(at) + 0.5) / clawku.u_size) + clawku_camera.at * 0.0);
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

} // namespace

String ClawkuScreenPass::wrap(const String &p_code) {
	return String(PASS_HEAD) + p_code + String(PASS_TAIL);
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
	String error;
	const Vector<uint8_t> spirv = rd->shader_compile_spirv_from_source(RenderingDevice::SHADER_STAGE_COMPUTE, wrap(p_code), RenderingDevice::SHADER_LANGUAGE_GLSL, &error, false);
	if (spirv.is_empty() || !error.is_empty()) {
		read_compiler_error(error.is_empty() ? String("The compiler produced nothing.") : error, out);
		return out;
	}
	out["ok"] = true;
	out["message"] = String();
	return out;
}

void ClawkuScreenPass::_free_rids(RID p_shader, RID p_copy_shader, RID p_sampler, RID p_depth_sampler, RID p_camera_buffer) {
	RenderingDevice *rd = RenderingDevice::get_singleton();
	if (!rd) {
		return;
	}
	// Freeing a shader frees the pipelines made from it.
	if (p_shader.is_valid()) {
		rd->free_rid(p_shader);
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
	Dictionary result;
	result["ok"] = false;
	result["line"] = 0;
	result["ran"] = false;
	if (source.strip_edges().is_empty()) {
		result["message"] = "No code.";
	} else {
		String error;
		RenderingDevice::ShaderStageSPIRVData stage;
		stage.shader_stage = RenderingDevice::SHADER_STAGE_COMPUTE;
		stage.spirv = rd->shader_compile_spirv_from_source(RenderingDevice::SHADER_STAGE_COMPUTE, wrap(source), RenderingDevice::SHADER_LANGUAGE_GLSL, &error, false);
		if (stage.spirv.is_empty() || !error.is_empty()) {
			read_compiler_error(error.is_empty() ? String("The compiler produced nothing.") : error, result);
		} else {
			shader = rd->shader_create_from_spirv({ stage }, "ClawkuScreenPass");
			if (shader.is_valid()) {
				pipeline = rd->compute_pipeline_create(shader);
			}
			result["ok"] = pipeline.is_valid();
			result["message"] = pipeline.is_valid() ? String() : String("The renderer refused the compiled pass.");
		}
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

		// The agent's function reads the picture and writes the work texture...
		RenderingDevice::Uniform u_work(RenderingDevice::UNIFORM_TYPE_IMAGE, 0, work);
		RenderingDevice::Uniform u_color(RenderingDevice::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 1, Vector<RID>({ sampler, color }));
		RenderingDevice::Uniform u_depth(RenderingDevice::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 2, Vector<RID>({ depth_sampler, depth }));
		RenderingDevice::Uniform u_camera(RenderingDevice::UNIFORM_TYPE_UNIFORM_BUFFER, 3, camera_buffer);
		RenderingDevice::ComputeListID list = rd->compute_list_begin();
		rd->compute_list_bind_compute_pipeline(list, pipeline);
		rd->compute_list_bind_uniform_set(list, cache->get_cache(shader, 0, u_work, u_color, u_depth, u_camera), 0);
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
	set_effect_callback_type(EFFECT_CALLBACK_TYPE_POST_TRANSPARENT);
	// The pass reads the picture's distances. With none of the engine's own effects on (no occlusion, no bounced
	// light), the renderer gave it an empty distance buffer and every pixel read as sky; asking for the normal and
	// roughness buffer makes the renderer lay the distances down first, as those effects do.
	set_needs_normal_roughness(true);
}

ClawkuScreenPass::~ClawkuScreenPass() {
	if (shader.is_valid() || copy_shader.is_valid() || sampler.is_valid()) {
		RenderingServer::get_singleton()->call_on_render_thread(callable_mp_static(&ClawkuScreenPass::_free_rids).bind(shader, copy_shader, sampler, depth_sampler, camera_buffer));
	}
}
