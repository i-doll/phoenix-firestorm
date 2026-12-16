// Weather: lightning bolts (fsprecipitation.cpp). Each bolt segment is two camera facing ribbons, core and halo, built
// on the CPU each frame relative to the camera; this only turns them into view and clip space.

/*[EXTRA_CODE_HERE]*/

in vec3 position;       // metres from the camera, agent axes
in vec4 diffuse_color;  // colour, alpha the ribbon's light
in vec2 texcoord0;      // x: -1 to 1 across the ribbon

out vec3 vary_pos;      // view space
out vec4 vary_color;
out float vary_across;

uniform mat4 fs_view_rot;   // agent axes -> view space, rotation only
uniform mat4 fs_proj;       // view space -> clip space, as rasterised

void main()
{
    vec4 p = fs_view_rot * vec4(position, 1.0);
    vary_pos = p.xyz;
    vary_color = diffuse_color;
    vary_across = texcoord0.x;
    gl_Position = fs_proj * p;
}
