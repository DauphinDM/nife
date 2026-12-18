#version 450

layout(location = 0) in vec3 fragColor;
layout(location = 1) in vec3 fragNormal;

layout(location = 0) out vec4 outColor;

void main() {
    vec3 n = normalize(fragNormal);
    vec3 keyDir = normalize(vec3(0.45, 0.78, 0.65));
    vec3 fillDir = normalize(vec3(-0.65, 0.18, 0.45));
    float key = max(dot(n, keyDir), 0.0);
    float fill = max(dot(n, fillDir), 0.0);
    vec3 lit = fragColor * (0.27 + 0.82 * key) + vec3(0.11, 0.07, 0.10) * fill;
    outColor = vec4(lit, 1.0);
}
