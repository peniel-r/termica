/*
 * termica - squircle geometry. See geometry.h.
 */

#include "geometry.h"

#include <SDL3/SDL_stdinc.h>

/* macOS Sequoia/Tahoe continuous corner default in points; SDL works in
 * pixels at 96 dpi before the display scale is applied. */
#define POINTS_PER_INCH 72.0f
#define PIXELS_PER_INCH 96.0f

int geometry_corner_radius_pt(float radius_pt, float display_scale)
{
    int radius;

    if (radius_pt <= 0.0f)
        return 0;
    if (display_scale <= 0.0f)
        display_scale = 1.0f;
    radius = (int)(radius_pt * (PIXELS_PER_INCH / POINTS_PER_INCH) *
                   display_scale + 0.5f);
    return radius < 4 ? 4 : radius;
}

int geometry_corner_radius(float display_scale)
{
    return geometry_corner_radius_pt(GEOMETRY_DEFAULT_CORNER_RADIUS_PT,
                                     display_scale);
}

bool geometry_inside_squircle(float offset_x, float offset_y, float radius)
{
    float x = SDL_fabsf(offset_x) / radius;
    float y = SDL_fabsf(offset_y) / radius;

    /* |x|^p + |y|^p <= 1 with p = GEOMETRY_SQUIRCLE_EXPONENT. */
    return SDL_powf(x, GEOMETRY_SQUIRCLE_EXPONENT) +
           SDL_powf(y, GEOMETRY_SQUIRCLE_EXPONENT) <= 1.0f;
}

bool geometry_inside_squircle_ring(float offset_x, float offset_y,
                                   float radius, float thickness)
{
    float inner_radius = radius - thickness;

    if (!geometry_inside_squircle(offset_x, offset_y, radius))
        return false;
    if (inner_radius <= 0.0f)
        return true;
    return !geometry_inside_squircle(offset_x, offset_y, inner_radius);
}

int geometry_squircle_arc(float centre_x, float centre_y, float radius,
                          float from_angle, float to_angle, int steps,
                          float *xs, float *ys)
{
    int point;

    if (steps < 1)
        steps = 1;
    for (point = 0; point <= steps; point++) {
        float angle = from_angle + (to_angle - from_angle) *
                      ((float)point / (float)steps);
        float cosine = SDL_cosf(angle);
        float sine = SDL_sinf(angle);
        /* Superellipse parametrisation for exponent p:
         * sign(c) * |c|^(2/p). */
        float x = SDL_powf(SDL_fabsf(cosine), 2.0f / GEOMETRY_SQUIRCLE_EXPONENT);
        float y = SDL_powf(SDL_fabsf(sine), 2.0f / GEOMETRY_SQUIRCLE_EXPONENT);
        if (cosine < 0.0f)
            x = -x;
        if (sine < 0.0f)
            y = -y;
        xs[point] = centre_x + radius * x;
        ys[point] = centre_y + radius * y;
    }
    return steps + 1;
}
