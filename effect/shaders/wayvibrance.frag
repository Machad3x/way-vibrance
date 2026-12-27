#version 140
// SPDX-FileCopyrightText: 2026 machadex
// SPDX-License-Identifier: GPL-2.0-or-later

// Per-channel RGB gain pass for the Way Vibrance effect.
// OffscreenEffect grabs the window with neutral paint data and only hands the
// saturation (the "vibrance") to this shader as a uniform, so it must be
// applied here, in linear space, exactly like KWin's own base shader does.

#include "colormanagement.glsl"
#include "saturation.glsl"

uniform sampler2D sampler;
uniform vec4 modulation;
uniform vec3 rgbGain;

in vec2 texcoord0;
out vec4 fragColor;

void main()
{
    vec4 tex = texture2D(sampler, texcoord0);
    tex = sourceEncodingToNitsInDestinationColorspace(tex);
    tex = adjustSaturation(tex);
    tex.rgb *= rgbGain;
    fragColor = nitsToDestinationEncoding(tex * modulation);
}
