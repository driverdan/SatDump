#include "task_scheduler.h"
#include "core/plugin.h"
#include <chrono>
#include <limits>
#include <thread>

namespace satdump
{
    void TaskScheduler::thread_func()
    {
        while (running)
        {
            // Lock the mutex and set up
            std::unique_lock<std::mutex> lock(task_mtx);
            time_t sleep_for = std::numeric_limits<time_t>::max();
            time_t wait_began = time(0);
            ScheduledTask *task_to_run = nullptr;

            // Look for next task to run
            for (auto &this_task : scheduled_tasks)
            {
                // This task is already due! Run it
                time_t next_run = this_task.second.last_run + this_task.second.run_interval;
                if (next_run <= wait_began)
                {
                    task_to_run = &this_task.second;
                    sleep_for = 0;
                    break;
                }

                // This task is the next one to run
                else if (sleep_for > wait_began - next_run)
                {
                    sleep_for = next_run - wait_began;
                    task_to_run = &this_task.second;
                }
            }

            // Sleep until next task, or we are woken up
            needs_update = false;
            if (sleep_for > 0)
                cv.wait_for(lock, std::chrono::seconds(sleep_for), [this] { return !running || needs_update; });
            std::this_thread::sleep_for(std::chrono::milliseconds(10)); // TODOREWORK. Hogs CPU otherwise...

            // Stop/Restart loop if needed
            if (!running || needs_update ||          // We were woken up because of a change in the program
                task_to_run == nullptr ||            // Spurious wake when no task scheduled
                wait_began + sleep_for > time(NULL)) // Spurious wake
                continue;

            // Run the task that should be due now, and mark it for next run
            eventBus->fire_event(task_to_run->evt.get(), task_to_run->evt_name);
            task_to_run->last_run = time(NULL);
        }
    }

    TaskScheduler::TaskScheduler() {}

    void TaskScheduler::start_thread() { task_thread = std::thread(&TaskScheduler::thread_func, this); }

    void TaskScheduler::stop()
    {
        // Set before taking the mutex, which the thread holds while it runs a task, so that it
        // does not start another task once the current one returns
        running = false;

        // Stopped from within a task (e.g. it called exit()). The thread holds the mutex and cannot
        // wait for itself, but it exits once the task returns
        if (task_thread.joinable() && task_thread.get_id() == std::this_thread::get_id())
        {
            task_thread.detach();
            return;
        }

        // Taking the mutex before notifying means the thread either has not checked the wait
        // predicate yet, and sees running is false, or is already waiting, and gets the wakeup.
        // It cannot miss it in between (#185)
        {
            std::lock_guard<std::mutex> lock(task_mtx);
        }
        cv.notify_one();
        if (task_thread.joinable())
            task_thread.join();
    }

    TaskScheduler::~TaskScheduler() { stop(); }
} // namespace satdump