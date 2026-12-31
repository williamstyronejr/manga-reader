#include "touch.h"

#include <math.h>

#define SLOP 10.0f // logical units; a finger never holds quite still
#define REST_NS 500000000u    // from here on it is not a tap
#define PAUSED_NS 60000000u   // held still for so long: no flick
#define SPEED_NS 100000000u   // the speed is that of the last moments
#define MAX_SPEED 8000.0f     // logical units per second

enum { SAMPLES = 16 };

typedef struct {
    float x, y;
    uint64_t time;
} Sample;

static struct {
    bool down, moved;
    int64_t finger;
    float scale;
    uint64_t start;
    float start_x, start_y;
    Sample samples[SAMPLES]; // the latest at `count - 1`, going around
    unsigned count;
} t;

static void add_sample(float x, float y)
{
    t.samples[t.count++ % SAMPLES] = (Sample){x, y, plat_now_ns()};
}

static Sample last_sample(void)
{
    return t.samples[(t.count - 1) % SAMPLES];
}

void touch_down(TouchSend *send, int64_t finger, float x, float y, float scale)
{
    if (t.down)
        return;
    t.down = true;
    t.moved = false;
    t.finger = finger;
    t.scale = scale;
    t.start = plat_now_ns();
    t.start_x = x;
    t.start_y = y;
    t.count = 0;
    add_sample(x, y);
    send((Event){.type = EVENT_TOUCH, .x = x, .y = y, .touch = true});
}

void touch_move(TouchSend *send, int64_t finger, float x, float y)
{
    if (!t.down || finger != t.finger)
        return;
    if (!t.moved) {
        if (hypotf(x - t.start_x, y - t.start_y) < SLOP * t.scale)
            return;
        // From here, not from where it was put down: that would be a jump.
        t.moved = true;
        t.count = 0;
        add_sample(x, y);
        return;
    }
    Sample last = last_sample();
    add_sample(x, y);
    // What is below the finger follows it, so the screen scrolls the other way.
    send((Event){.type = EVENT_SCROLL, .x = x, .y = y, .side = (last.x - x) / t.scale,
                 .amount = (last.y - y) / t.scale, .smooth = true, .touch = true});
}

static float limited(float speed)
{
    return fmaxf(-MAX_SPEED, fminf(speed, MAX_SPEED));
}

void touch_up(TouchSend *send, int64_t finger)
{
    if (!t.down || finger != t.finger)
        return;
    t.down = false;
    uint64_t now = plat_now_ns();
    Event event = {.x = t.start_x, .y = t.start_y, .touch = true};
    if (t.moved) {
        event.type = EVENT_FLING;
        Sample last = last_sample(), first = last;
        for (unsigned i = 1; i <= t.count && i <= SAMPLES; i++) {
            Sample sample = t.samples[(t.count - i) % SAMPLES];
            if (now - sample.time > SPEED_NS)
                break;
            first = sample;
        }
        float seconds = (float)(last.time - first.time) / 1e9f;
        if (now - last.time < PAUSED_NS && seconds > 0.005f) {
            event.side = limited((first.x - last.x) / t.scale / seconds);
            event.amount = limited((first.y - last.y) / t.scale / seconds);
        }
        send(event);
    } else if (now - t.start >= REST_NS) {
        event.type = EVENT_POINTER;
        send(event);
    } else {
        event.type = EVENT_CLICK;
        send(event);
        event.type = EVENT_RELEASE;
        send(event);
    }
}

void touch_cancel(TouchSend *send)
{
    if (t.down && t.moved)
        send((Event){.type = EVENT_FLING, .touch = true});
    t.down = false;
}
