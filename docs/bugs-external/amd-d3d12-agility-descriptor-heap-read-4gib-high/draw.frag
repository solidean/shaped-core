#version 450
// Every pixel is src[7], read through the descriptor buffer.
layout(set = 0, binding = 0) readonly buffer values { uint v[]; };
layout(location = 0) out float color;
void main() { color = float(v[7]); }
