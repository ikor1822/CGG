#version 450

layout(location = 0) in vec3 world_normal;
layout(location = 1) in vec3 world_position;
layout(location = 2) in vec2 uv;

layout(location = 0) out vec4 out_color;

layout(set = 0, binding = 0, std140) uniform SceneUniform {
    vec4 camera;
    vec4 camera_projection;
    vec4 light_direction;
    vec4 light_color;
    vec4 specular_shininess;
    vec4 rotation;
} scene;

layout(set = 0, binding = 1) uniform sampler2D albedo_texture;

void main() {
    vec3 albedo = texture(albedo_texture, uv).rgb;

    vec3 N = normalize(world_normal);

    vec3 light_vec = scene.light_direction.xyz;

    vec3 L = length(light_vec) > 0.0001
        ? normalize(-light_vec)
        : vec3(0.0, 1.0, 0.0);

    vec3 V = normalize(scene.camera.xyz - world_position);
    vec3 H = normalize(L + V);

    float diffuse = max(dot(N, L), 0.0);

    float specular_factor = 0.0;

    if (diffuse > 0.0) {
        specular_factor = pow(
            max(dot(N, H), 0.0),
            max(scene.specular_shininess.w, 1.0)
        );
    }

    vec3 light_color = scene.light_color.rgb;

    float intensity = scene.light_direction.w;
    float ambient = scene.light_color.w;

    vec3 ambient_color = albedo * ambient;

    vec3 diffuse_color =
        albedo * light_color * intensity * diffuse;

    vec3 specular =
        scene.specular_shininess.rgb
        * light_color
        * intensity
        * specular_factor;

    out_color = vec4(
        clamp(ambient_color + diffuse_color + specular, 0.0, 1.0),
        1.0
    );
}