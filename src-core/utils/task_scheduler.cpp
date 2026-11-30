#include "task_scheduler.h"
#include "core/plugin.h"
#include <algorithm>
#include <chrono>
#include <limits>
#include <thread>

namespace satdump
{
    namespace
    {
        // Longest the thread waits at once, in seconds
        constexpr time_t MAX_WAIT = 1;
    } // namespace

    void TaskScheduler::thread_func(std::shared_ptr<State> st)
    {
        // Read by on_task_thread(), from within tasks. Not taken from task_thread, which
        // start_thread() is still assigning while this thread already runs
        st->thread_id = std::this_thread::get_id();

        while (st->running)
        {
            // Lock the mutex and set up
            std::unique_lock<std::mutex> lock(st->task_mtx);
            time_t sleep_for = std::numeric_limits<time_t>::max();
            time_t wait_began = time(0);
            std::map<std::string, ScheduledTask>::iterator task_to_run = st->scheduled_tasks.end();

            // Look for next task to run
            for (auto it = st->scheduled_tasks.begin(); it != st->scheduled_tasks.end(); it++)
            {
                // This task is already due! Run it
                time_t next_run = it->second.last_run + it->second.run_interval;
                if (next_run <= wait_began)
                {
                    task_to_run = it;
                    sleep_for = 0;
                    break;
                }

                // This task is the next one to run
                else if (sleep_for > next_run - wait_began)
                {
                    sleep_for = next_run - wait_began;
                    task_to_run = it;
                }
            }

            // Sleep until next task, or we are woken up.
            // Waits are capped, so a wakeup from stop() that came at the wrong time (it does not
            // always take the mutex, see stop()) delays stopping by at most MAX_WAIT. This also
            // keeps the wait well within range when no task is scheduled (#186)
            st->needs_update = false;
            if (sleep_for > 0)
                st->cv.wait_for(lock, std::chrono::seconds(std::min(sleep_for, MAX_WAIT)), [&st] { return !st->running || st->needs_update; });
            std::this_thread::sleep_for(std::chrono::milliseconds(10)); // TODOREWORK. Hogs CPU otherwise...

            // Stop/Restart loop if needed
            if (!st->running || st->needs_update || // We were woken up because of a change in the program
                task_to_run == st->scheduled_tasks.end() || // Spurious wake when no task scheduled
                wait_began + sleep_for > time(NULL))        // Spurious wake, or a capped wait
                continue;

            // Run the task that should be due now, without holding the mutex, so that the task
            // can add or remove tasks (#187). The copy keeps the event alive even if the task
            // is removed meanwhile
            std::string task_name = task_to_run->first;
            ScheduledTask task = task_to_run->second;
            lock.unlock();
            eventBus->fire_event(task.evt.get(), task.evt_name);
            lock.lock();

            // Mark it for next run, unless it was removed or replaced while it ran. The map may
            // have changed, so the iterator cannot be used any more
            auto ran = st->scheduled_tasks.find(task_name);
            if (ran != st->scheduled_tasks.end() && ran->second.evt == task.evt && ran->second.last_run == task.last_run &&
                ran->second.run_interval == task.run_interval)
                ran->second.last_run = time(NULL);
        }

        // Thread ids can be reused once the thread is gone
        st->thread_id = std::thread::id();
    }

    TaskScheduler::TaskScheduler() {}

    void TaskScheduler::start_thread()
    {
        // The thread takes the mutex before it looks for a task to run, so a task that destroys
        // the scheduler (and detaches task_thread) runs only once task_thread is assigned
        std::lock_guard<std::mutex> lock(st->task_mtx);
        task_thread = std::thread(&TaskScheduler::thread_func, st);
    }

    bool TaskScheduler::on_task_thread() const { return st->thread_id == std::this_thread::get_id(); }

    void TaskScheduler::stop()
    {
        // Checked by the thread before it runs a task, so it does not start another one once the
        // task in progress returns
        st->running = false;

        // Called from within a task (e.g. it called exit() or exitSatDump()). The thread exits
        // once the task returns. It cannot wait for itself
        if (on_task_thread())
            return;

        // Taking the mutex before notifying means the thread either has not checked the wait
        // predicate yet, and sees running is false, or is already waiting, and gets the wakeup
        // (#185). The mutex is only tried, never waited for: on Windows, exit handlers of a DLL
        // run after the thread was terminated, maybe while holding it. If the try fails, the wait
        // cap in thread_func() bounds the delay
        if (st->task_mtx.try_lock())
            st->task_mtx.unlock();
        st->cv.notify_all();

        if (task_thread.joinable())
            task_thread.join();
    }

    TaskScheduler::~TaskScheduler()
    {
        stop();

        // Destroyed from within a task. The thread holds its own reference to the state, so it
        // can exit safely once the task returns
        if (on_task_thread())
            task_thread.detach();
    }
} // namespace satdump