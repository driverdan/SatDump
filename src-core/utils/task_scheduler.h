#pragma once

/**
 * @file task_scheduler.h
 * @brief Time-based task scheduler
 */

#include <atomic>
#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace satdump
{
    /**
     * @brief Struct holding a scheduled task
     *
     * This struct is not intended to be created directly. It is used internally in satdump::TaskScheduler
     *
     * @param evt shared pointer to an EventBus event struct
     * @param evt_name the name of the struct. Must match typeid(T).name()
     * @param last_run timestamp of the last time the task was run
     * @param run_interval time, in seconds, between task runs
     */
    struct ScheduledTask
    {
        std::shared_ptr<void> evt = nullptr;
        std::string evt_name;
        time_t last_run = 0;
        time_t run_interval = 0;
    };

    /**
     * @brief SatDump's internal task scheduler
     *
     * Upon creation, this class creates a single thread that runs scheduled tasks as registered
     * by other parts of the program. Developers can add and remove scheduled tasks by adding an
     * EventBus event struct, along with the last run time and the run interval. Only one task is
     * run at a time. By design, only one instance of this class is shared throughout the program.
     *
     * The state the thread uses is held in a shared State struct that the thread keeps a reference
     * to, so the scheduler can be stopped, or even destroyed, from within one of its own tasks
     * (e.g. a task calling exit()) without the thread touching freed memory afterwards.
     *
     * @param st internal; state shared with the thread (see State)
     * @param task_thread the std::thread that runs scheduled tasks
     */
    class TaskScheduler
    {
    private:
        /**
         * @brief State shared between the scheduler and its thread
         *
         * @param running should the task scheduler thread still be running
         * @param needs_update a task has just been added/removed
         * @param scheduled_tasks a map of the scheduled task name as defined by the user,
         *        and the associated ScheduledTask struct
         * @param task_mtx a mutex to protect the scheduled_tasks map from cross-thread operation.
         *        The thread does not hold it while it runs a task, so tasks may add or remove tasks
         * @param cv a condition_variable that controls waiting for a task in the task_thread
         * @param thread_id id of the thread, stored by the thread itself before it runs any task
         */
        struct State
        {
            std::atomic<bool> running = true;
            std::atomic<std::thread::id> thread_id;
            bool needs_update = false;
            std::map<std::string, ScheduledTask> scheduled_tasks;
            std::mutex task_mtx;
            std::condition_variable cv;
        };

        std::shared_ptr<State> st = std::make_shared<State>();
        std::thread task_thread;

        /**
         * @brief The function to run within task_thread
         */
        static void thread_func(std::shared_ptr<State> st);

        /**
         * @brief Whether this is called from task_thread, i.e. from within a task
         */
        bool on_task_thread() const;

    public:
        TaskScheduler();
        ~TaskScheduler();

        /**
         * @brief Add a new scheduled task
         *
         * If a task is added with a name that already exists, the old task will be overwritten.
         *
         * @param task_name the name of the scheduled task. Arbitrary, but must be used to delete
         *        the task later
         * @param evt a shared pointer to the EventBus event struct you want to schedule
         * @param last_run timestamp of the last time the task was run
         * @param run_interval time, in seconds, between task runs
         */
        template <typename T>
        void add_task(std::string task_name, std::shared_ptr<T> evt, time_t last_run, time_t run_interval)
        {
            // Add Task
            {
                std::lock_guard<std::mutex> lock(st->task_mtx);
                st->scheduled_tasks[task_name] = {evt, typeid(T).name(), last_run, run_interval};
                st->needs_update = true;
            }

            // Notify thread
            st->cv.notify_one();
        }

        /**
         * @brief Remove a scheduled task. Does nothing if no task by the given name is registered.
         *
         * If the task is running, this does not wait for it to return, so state its handler uses
         * must not be freed just because this returned. stop() does wait for the running task.
         *
         * @param task_name the name of the scheduled task. Arbitrary, but must match the name used
         *        to add the task
         */
        void del_task(std::string task_name)
        {
            // Delete Task
            {
                std::lock_guard<std::mutex> lock(st->task_mtx);
                st->scheduled_tasks.erase(task_name);
                st->needs_update = true;
            }

            // Notify thread
            st->cv.notify_one();
        }

        void start_thread();

        /**
         * @brief Stop the task scheduler thread. Once stopped, no task will run again,
         * and the scheduler cannot be started again.
         *
         * Called from another thread, this waits for the task in progress (if any) to return,
         * and for the thread to exit. Called from within a task, it returns at once, and the
         * thread exits once the task returns. Safe to call any number of times, from any thread.
         */
        void stop();
    };
} // namespace satdump