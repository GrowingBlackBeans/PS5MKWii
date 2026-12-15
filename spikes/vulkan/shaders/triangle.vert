#version 450
// A triangle spinning about the screen centre; time and aspect ratio come as push constants.
layout(push_constant) uniform Push { float time; float aspect; } pc;
layout(location = 0) out vec3 color;
void main() {
    const vec2 corners[3] = vec2[](vec2(0.0, -0.6), vec2(0.52, 0.3), vec2(-0.52, 0.3));
    const vec3 colors[3] = vec3[](vec3(1.0, 0.15, 0.1), vec3(0.1, 0.4, 1.0), vec3(1.0, 0.75, 0.0));
    float a = pc.time * 1.2;
    vec2 p = mat2(cos(a), sin(a), -sin(a), cos(a)) * corners[gl_VertexIndex];
    gl_Position = vec4(p.x / pc.aspect, p.y, 0.0, 1.0);
    color = colors[(gl_VertexIndex + int(pc.time)) % 3];
}
