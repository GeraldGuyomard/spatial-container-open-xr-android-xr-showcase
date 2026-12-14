//
// Copyright 2026 Gerald Guyomard
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     https://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

// The scene's shaders. The build runs this file through the C preprocessor before embedding it
// (CMakeLists.txt), so it can include the structs it shares with the C++ code.
#include "shader_types.h"

@group(0) @binding(0) var<uniform> u : Uniforms;

struct VertexIn {
    @location(0) position : vec3f,
    @location(1) normal : vec3f,
    @location(2) color : vec3f,
};

struct VertexOut {
    @builtin(position) position : vec4f,
    @location(0) normal : vec3f,
    @location(1) color : vec3f,
    @location(2) objectNormal : vec3f,
};

@vertex fn vs_main(in : VertexIn) -> VertexOut {
    var out : VertexOut;
    out.position = u.mvp * vec4f(in.position, 1.0);
    out.normal = (u.model * vec4f(in.normal, 0.0)).xyz;
    out.color = in.color;
    out.objectNormal = in.normal;
    return out;
}

@fragment fn fs_lit(in : VertexOut) -> @location(0) vec4f {
    let light = normalize(vec3f(0.4, 0.8, 0.5));
    let diffuse = 0.35 + 0.65 * max(dot(normalize(in.normal), light), 0.0);
    // tint.w selects the palette: 0 = cool blues, 1 = plain white.
    // Each face gets its own shade from its object-space normal so the faces stay distinct.
    let f = in.objectNormal * 0.5 + 0.5;
    let cool = vec3f(0.10 + 0.15 * f.z, 0.40 + 0.35 * f.x, 0.70 + 0.30 * f.y);
    let base = select(cool, vec3f(0.95), u.tint.w > 0.5);
    return vec4f(base * diffuse * u.tint.rgb, 1.0);
}

@fragment fn fs_unlit(in : VertexOut) -> @location(0) vec4f {
    return vec4f(in.color * u.tint.rgb, 1.0);
}
