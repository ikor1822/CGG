#version 450

layout(location = 0) in vec3 in_position;
layout(location = 1) in vec3 in_normal;
layout(location = 2) in vec2 in_uv;

layout(location = 0) out vec3 world_normal;
layout(location = 1) out vec3 world_position;
layout(location = 2) out vec2 uv;

layout(set = 0, binding = 0, std140) uniform SceneUniform {
    vec4 camera;
    vec4 camera_projection;
    vec4 light_direction;
    vec4 light_color;
    vec4 specular_shininess;
    vec4 rotation;
} scene;

void main() {
    float c = cos(scene.rotation.x);
    float s = sin(scene.rotation.x);

    vec3 wp = vec3(
        in_position.x * c + in_position.z * s,
        in_position.y,
        -in_position.x * s + in_position.z * c
    );

    vec3 wn = normalize(vec3(
        in_normal.x * c + in_normal.z * s,
        in_normal.y,
        -in_normal.x * s + in_normal.z * c
    ));

    world_position = wp;
    world_normal = wn;
    uv = in_uv;

    vec3 v = wp - scene.camera.xyz;

    float yaw = scene.camera.w;
    float pitch = scene.camera_projection.x;

    float cy = cos(yaw);
    float sy = sin(yaw);
    float cp = cos(pitch);
    float sp = sin(pitch);

    v = vec3(
        v.x * cy - v.z * sy,
        v.y,
        v.x * sy + v.z * cy
    );

    v = vec3(
        v.x,
        v.y * cp - v.z * sp,
        v.y * sp + v.z * cp
    );

    float f = 1.0 / tan(max(scene.camera_projection.y, 0.1) * 0.5);
    float aspect = max(scene.camera_projection.z, 0.001);

    float zn = 0.1;
    float zf = 100.0;

    float clip_x = v.x * f / aspect;
    float clip_y = -v.y * f;
    float clip_z = v.z * (zf / (zn - zf)) - (zn * zf) / (zf - zn);
    float clip_w = -v.z;

    gl_Position = vec4(clip_x, clip_y, clip_z, clip_w);
}