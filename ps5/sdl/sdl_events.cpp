/*
 * PS5MKWii SDL shim: the event queue (SDL_events.h).
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * One queue, as SDL's: SDL_PushEvent stamps the time, tells every watcher, and queues the event; SDL_PollEvent and
 * SDL_WaitEvent first run every device pump (the PS5's pads), as SDL pumps the OS.
 */
#include "sdl_internal.hpp"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <utility>
#include <vector>

using namespace mkw::sdl;

namespace
{
constexpr size_t max_queued = 65535; // SDL_MAX_QUEUED_EVENTS
std::mutex g_lock;
std::condition_variable g_ready;
std::deque<SDL_Event> g_queue;
std::vector<std::pair<SDL_EventFilter, void *>> g_watches;
std::vector<Pump> g_pumps;
Uint32 g_next_user_event = SDL_EVENT_USER;

void pump_all()
{
    std::vector<Pump> pumps;
    {
        std::lock_guard lock(g_lock);
        pumps = g_pumps;
    }
    for (Pump p : pumps)
        p();
}
} // namespace

namespace mkw::sdl
{
void add_pump(Pump pump)
{
    std::lock_guard lock(g_lock);
    if (std::find(g_pumps.begin(), g_pumps.end(), pump) == g_pumps.end())
        g_pumps.push_back(pump);
}

bool push_event(SDL_Event &event)
{
    if (event.common.timestamp == 0)
        event.common.timestamp = ticks_ns();
    std::vector<std::pair<SDL_EventFilter, void *>> watches;
    {
        std::lock_guard lock(g_lock);
        watches = g_watches;
    }
    for (auto &[filter, userdata] : watches) // SDL ignores what a watch returns
        filter(userdata, &event);
    {
        std::lock_guard lock(g_lock);
        if (g_queue.size() >= max_queued)
            return set_error("Event queue is full (%d events)", static_cast<int>(max_queued));
        g_queue.push_back(event);
    }
    g_ready.notify_all();
    return true;
}
} // namespace mkw::sdl

extern "C" bool SDL_PushEvent(SDL_Event *event)
{
    if (event == nullptr)
        return invalid_param("event");
    return push_event(*event);
}

extern "C" bool SDL_PollEvent(SDL_Event *event)
{
    pump_all();
    std::lock_guard lock(g_lock);
    if (g_queue.empty())
        return false;
    if (event != nullptr) // with no event pointer SDL only reports whether one is waiting
    {
        *event = g_queue.front();
        g_queue.pop_front();
    }
    return true;
}

extern "C" bool SDL_WaitEventTimeoutNS(SDL_Event *event, Sint64 timeout_ns)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(timeout_ns);
    for (;;)
    {
        if (SDL_PollEvent(event))
            return true;
        if (timeout_ns >= 0 && std::chrono::steady_clock::now() >= deadline)
            return false;
        // Pumps run on this thread, so wake at least every millisecond to run them again.
        std::unique_lock lock(g_lock);
        g_ready.wait_for(lock, std::chrono::milliseconds(1), [] { return !g_queue.empty(); });
    }
}

extern "C" bool SDL_WaitEvent(SDL_Event *event)
{
    return SDL_WaitEventTimeoutNS(event, -1);
}

extern "C" bool SDL_AddEventWatch(SDL_EventFilter filter, void *userdata)
{
    std::lock_guard lock(g_lock);
    g_watches.emplace_back(filter, userdata);
    return true;
}

extern "C" void SDL_RemoveEventWatch(SDL_EventFilter filter, void *userdata)
{
    std::lock_guard lock(g_lock);
    auto it = std::find(g_watches.begin(), g_watches.end(), std::make_pair(filter, userdata));
    if (it != g_watches.end())
        g_watches.erase(it);
}

extern "C" Uint32 SDL_RegisterEvents(int numevents)
{
    std::lock_guard lock(g_lock);
    if (numevents <= 0 || g_next_user_event + static_cast<Uint32>(numevents) > SDL_EVENT_LAST + 1u)
        return 0;
    const Uint32 first = g_next_user_event;
    g_next_user_event += static_cast<Uint32>(numevents);
    return first;
}

// The window an event belongs to, for the event types that carry a window ID.
extern "C" SDL_Window *SDL_GetWindowFromEvent(const SDL_Event *event)
{
    if (event == nullptr)
    {
        invalid_param("event");
        return nullptr;
    }
    SDL_WindowID id = 0;
    const Uint32 type = event->type;
    if (type >= SDL_EVENT_WINDOW_FIRST && type <= SDL_EVENT_WINDOW_LAST)
        id = event->window.windowID;
    else
        switch (type)
        {
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP:
            id = event->key.windowID;
            break;
        case SDL_EVENT_TEXT_EDITING:
            id = event->edit.windowID;
            break;
        case SDL_EVENT_TEXT_INPUT:
            id = event->text.windowID;
            break;
        case SDL_EVENT_MOUSE_MOTION:
            id = event->motion.windowID;
            break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP:
            id = event->button.windowID;
            break;
        case SDL_EVENT_MOUSE_WHEEL:
            id = event->wheel.windowID;
            break;
        default:
            return nullptr;
        }
    return SDL_GetWindowFromID(id);
}
