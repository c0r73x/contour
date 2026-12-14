#version 440

// One triangle covering the whole viewport, generated from the vertex index (no vertex buffer). Used
// by the glow's blur passes, whose fragment shader addresses the source by gl_FragCoord.

void main()
{
    const vec2 corners[3] = vec2[3](vec2(0.0, 0.0), vec2(2.0, 0.0), vec2(0.0, 2.0));
    vec2 corner = corners[gl_VertexIndex];
    gl_Position = vec4(corner * 2.0 - 1.0, 0.0, 1.0);
}
