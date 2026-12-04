#version 450

layout(location = 0) in vec3 in_position;

layout(set = 0, binding = 0, std140) uniform SceneUniform {
    vec4 camera;
    vec4 camera_projection;
    vec4 light_direction;
    vec4 light_color;
    vec4 specular_shininess;
    vec4 rotation;
    mat4 light_view_projection;
} scene;

void main() {
    float c = cos(scene.rotation.x);
    float s = sin(scene.rotation.x);
    vec3 position = vec3(
        in_position.x * c + in_position.z * s,
        in_position.y,
        -in_position.x * s + in_position.z * c
    );
    gl_Position = scene.light_view_projection * vec4(position, 1.0);
}
