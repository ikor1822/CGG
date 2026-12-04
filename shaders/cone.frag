#version 450

layout(location = 0) in vec3 world_normal;
layout(location = 1) in vec3 world_position;
layout(location = 2) in vec2 uv;
layout(location = 3) in vec4 light_space_position;
layout(location = 0) out vec4 out_color;

layout(set = 0, binding = 0, std140) uniform SceneUniform {
    vec4 camera;
    vec4 camera_projection;
    vec4 light_direction;
    vec4 light_color;
    vec4 specular_shininess;
    vec4 rotation;
    mat4 light_view_projection;
} scene;

layout(set = 0, binding = 1) uniform sampler2D albedo_texture;
layout(set = 0, binding = 2) uniform sampler2DShadow shadow_map;

float shadowVisibility(vec4 light_position) {
    if (light_position.w <= 0.0) return 1.0;
    vec3 projected = light_position.xyz / light_position.w;
    vec2 shadow_uv = projected.xy * 0.5 + 0.5;
    float depth = projected.z;
    if (shadow_uv.x < 0.0 || shadow_uv.x > 1.0 ||
        shadow_uv.y < 0.0 || shadow_uv.y > 1.0 ||
        depth < 0.0 || depth > 1.0) return 1.0;

    float bias = 0.0015;
    vec2 texel = 1.0 / vec2(textureSize(shadow_map, 0));
    float visibility = 0.0;
    for (int x = -1; x <= 1; ++x) {
        for (int y = -1; y <= 1; ++y) {
            visibility += texture(shadow_map,
                vec3(shadow_uv + vec2(x, y) * texel, depth - bias));
        }
    }
    return visibility / 9.0;
}

void main() {
    vec3 albedo = texture(albedo_texture, uv).rgb;
    vec3 N = normalize(world_normal);
    vec3 light_vec = scene.light_direction.xyz;
    vec3 L = length(light_vec) > 0.0001 ? normalize(-light_vec) : vec3(0.0, 1.0, 0.0);
    vec3 V = normalize(scene.camera.xyz - world_position);
    vec3 H = normalize(L + V);
    float diffuse = max(dot(N, L), 0.0);
    float specular_factor = diffuse > 0.0
        ? pow(max(dot(N, H), 0.0), max(scene.specular_shininess.w, 1.0)) : 0.0;

    float visibility = shadowVisibility(light_space_position);
    vec3 light_color = scene.light_color.rgb;
    float intensity = scene.light_direction.w;
    float ambient = scene.light_color.w;
    vec3 ambient_color = albedo * ambient;
    vec3 diffuse_color = albedo * light_color * intensity * diffuse * visibility;
    vec3 specular = scene.specular_shininess.rgb * light_color * intensity * specular_factor * visibility;
    out_color = vec4(clamp(ambient_color + diffuse_color + specular, 0.0, 1.0), 1.0);
}
