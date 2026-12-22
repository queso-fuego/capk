/* capk scroll: a list that a finger moves, that a quick one leaves moving for a while, and a mouse's
 * wheel moves too. */
#include "capk.h"
#include <math.h>

int capk_scroll_input(capk_app *a, capk_scroll *s, float *y, const AInputEvent *e, capk_box view, int notch)
{
    float at = AMotionEvent_getY(e, 0);
    int64_t t = AMotionEvent_getEventTime(e);
    int tap = 0;
    switch (AMotionEvent_getAction(e) & AMOTION_EVENT_ACTION_MASK) {
    case AMOTION_EVENT_ACTION_SCROLL:
        *y -= AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_VSCROLL, 0) * (float)notch;
        break;
    case AMOTION_EVENT_ACTION_DOWN:
        if (s->fling != 0) capk_animate(a, 0);
        /* a finger that stops the list picks nothing */
        *s = (capk_scroll){ .on = capk_inside(view, AMotionEvent_getX(e, 0), at), .moved = s->fling != 0, .y0 = at, .last = at, .t = t };
        break;
    case AMOTION_EVENT_ACTION_MOVE:
        if (!s->on || (!s->moved && fabsf(at - s->y0) < (float)capk_dp(a, 8))) return 0;
        if (s->moved) {
            if (t > s->t) s->speed = s->speed * 0.4f + (at - s->last) / ((float)(t - s->t) / 1e9f) * 0.6f;
            *y -= at - s->last;
        }
        s->moved = 1;
        s->last = at;
        s->t = t;
        break;
    case AMOTION_EVENT_ACTION_UP:
        tap = s->on && !s->moved;
        if (s->on && s->moved && t - s->t < 80000000 && fabsf(s->speed) > (float)capk_dp(a, 200)) {
            s->fling = s->speed;
            capk_animate(a, 1);
        }
        s->on = 0;
        break;
    case AMOTION_EVENT_ACTION_CANCEL:
        s->on = 0;
        break;
    }
    capk_redraw(a);
    return tap;
}

void capk_scroll_move(capk_app *a, capk_scroll *s, float *y, int most)
{
    if (s->fling != 0) {
        *y -= s->fling * a->dt;
        s->fling *= expf(-a->dt * 2.5f);
        if (fabsf(s->fling) < (float)capk_dp(a, 30)) { s->fling = 0; capk_animate(a, 0); }
        else capk_redraw(a);                    /* with capk_gl, capk_animate alone does not call app_draw */
    }
    float to = *y > (float)most ? (float)most : *y;
    if (to < 0) to = 0;
    if (to != *y && s->fling != 0) { s->fling = 0; capk_animate(a, 0); }        /* at the end nothing moves any more */
    *y = to;
}

void capk_scroll_stop(capk_app *a, capk_scroll *s)
{
    if (s->fling != 0) capk_animate(a, 0);
    *s = (capk_scroll){ 0 };
}

void capk_scroll_bar(capk_canvas *c, const capk_app *a, float y, int all, capk_box view, uint32_t color)
{
    if (all <= view.h) return;
    capk_access_list(c, view, y, (float)(all - view.h));
    int h = (int)((int64_t)view.h * view.h / all), least = capk_dp(a, 24);
    if (h < least) h = least;
    capk_rect(c, a->width - a->safe_right - capk_dp(a, 4), view.y + (int)(y / (float)(all - view.h) * (float)(view.h - h)), capk_dp(a, 3), h, color);
}
