// TS2 own renderer, hardware rasterization (17 Dec 2026, Vulkan): one fragment = one primitive at one PS2 pixel. Pixel
// interlock (ordered) keeps the GS order per pixel, exactly what the tile loop's submission-order walk gave; inside it the
// same drawPrim as the compute path writes GS memory, sub-pixel planes and expansion bits.
layout(pixel_interlock_ordered) in;
layout(location = 0) flat in uint v_p;
void main()
{
    const int x = int(gl_FragCoord.x), y = int(gl_FragCoord.y);
    const uint p = v_p;
    const ivec4 bb = ivec4(pi(p, 2u), pi(p, 3u), pi(p, 4u), pi(p, 5u));
    const bool in_box = !(x < bb.x || x > bb.z || y < bb.y || y > bb.w);
    beginInvocationInterlockARB();
    if (in_box) drawPrim(p, x, y);
    endInvocationInterlockARB();
}
