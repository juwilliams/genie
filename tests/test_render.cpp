#include "test_framework.h"

#include "gfx/model_renderer.h"

using namespace genie;
using namespace genie::gfx;

TEST_CASE("box_on_screen keeps boxes in view and skips the rest")
{
    // A camera at the origin looking down -z.
    const Mat4 vp = Mat4::perspective(1.0f, 1.5f, 1.0f, 100.0f) * Mat4::look_at({0, 0, 0}, {0, 0, -1}, {0, 1, 0});
    const float ahead[6] = {-1, -1, -11, 1, 1, -9};
    const float behind[6] = {-1, -1, 9, 1, 1, 11};
    const float left[6] = {-60, -1, -11, -50, 1, -9};
    const float beyond_far[6] = {-1, -1, -300, 1, 1, -200};
    // A wall that crosses the camera's plane: its corners are behind and to
    // both sides, but part of it is in view.
    const float around[6] = {-20, -1, -5, 20, 1, 5};
    CHECK(ModelRenderer::box_on_screen(vp, ahead));
    CHECK(!ModelRenderer::box_on_screen(vp, behind));
    CHECK(!ModelRenderer::box_on_screen(vp, left));
    CHECK(!ModelRenderer::box_on_screen(vp, beyond_far));
    CHECK(ModelRenderer::box_on_screen(vp, around));
    // The instance's own placement moves the box into view.
    CHECK(ModelRenderer::box_on_screen(vp * Mat4::translation(0, 0, -20), behind));
}
