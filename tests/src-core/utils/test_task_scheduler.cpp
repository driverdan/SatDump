#include "core/plugin.h"
#include "utils/task_scheduler.h"
#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <condition_variable>
#include <ctime>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#ifndef _WIN32
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <sys/wait.h>
#include <unistd.h>
#endif

// TaskScheduler fires due tasks through the global satdump::eventBus. EventBus has no way to remove
// handlers, so each test registers a handler for an event type private to this file; the handler
// only holds a shared_ptr to its recorder, so it stays harmless once the test is over.
//
// Every test uses its own TaskScheduler instance, never the global satdump::taskScheduler.

namespace
{
    // Counts events per tag and lets a test wait for them
    struct Recorder
    {
        std::mutex mtx;
        std::condition_variable cv;
        std::map<std::string, int> counts;
        std::map<std::string, int> last_payload;

        void hit(const std::string &tag, int payload)
        {
            {
                std::lock_guard<std::mutex> l(mtx);
                counts[tag]++;
                last_payload[tag] = payload;
            }
            cv.notify_all();
        }

        int count(const std::string &tag)
        {
            std::lock_guard<std::mutex> l(mtx);
            return counts.count(tag) ? counts[tag] : 0;
        }

        bool waitFor(const std::string &tag, int n, std::chrono::milliseconds timeout)
        {
            std::unique_lock<std::mutex> l(mtx);
            return cv.wait_for(l, timeout, [&] { return counts.count(tag) && counts[tag] >= n; });
        }
    };

    struct SchedEventA
    {
        int payload;
    };
    struct SchedEventB
    {
        int payload;
    };
    struct SchedEventC
    {
        int payload;
    };
    struct SchedEventD
    {
        int payload;
    };
    struct SchedEventE
    {
        int payload;
    };
    struct SchedEventF
    {
        int payload;
    };
    struct SchedEventG
    {
        int payload;
    };
    struct SchedEventH
    {
        int payload;
    };
    struct SchedEventI
    {
        int payload;
    };
    struct SchedEventJ
    {
        int payload;
    };
    struct SchedEventK
    {
        int payload;
    };
    struct SchedEventL
    {
        int payload;
    };
    struct SchedEventM
    {
        int payload;
    };
    struct SchedEventN
    {
        int payload;
    };
    struct SchedEventO
    {
        int payload;
    };
    struct SchedEventP
    {
        int payload;
    };
    struct SchedEventQ
    {
        int payload;
    };
    struct SchedEventR
    {
        int payload;
    };
    struct SchedEventS
    {
        int payload;
    };

    // Set from within a task, waited for by the test
    struct Flag
    {
        std::mutex mtx;
        std::condition_variable cv;
        bool set = false;

        void raise()
        {
            {
                std::lock_guard<std::mutex> l(mtx);
                set = true;
            }
            cv.notify_all();
        }

        bool wait(std::chrono::milliseconds timeout)
        {
            std::unique_lock<std::mutex> l(mtx);
            return cv.wait_for(l, timeout, [&] { return set; });
        }
    };

    template <typename T>
    std::shared_ptr<Recorder> listen(const std::string &tag)
    {
        auto rec = std::make_shared<Recorder>();
        satdump::eventBus->register_handler<T>([rec, tag](T e) { rec->hit(tag, e.payload); });
        return rec;
    }

    const auto LONG_TIMEOUT = std::chrono::milliseconds(20000);

    // Lets the scheduler thread run any extra (unwanted) task before the test checks the counts
    void settle() { std::this_thread::sleep_for(std::chrono::milliseconds(150)); }
} // namespace

TEST_CASE("TaskScheduler fires a due task once and reschedules it", "[utils][task_scheduler]")
{
    auto rec = listen<SchedEventA>("a");
    {
        satdump::TaskScheduler sched;
        // last_run 0 means the task is long overdue; the hour long interval keeps it from repeating
        sched.add_task("unit_test_a", std::make_shared<SchedEventA>(SchedEventA{1234}), 0, 3600);
        sched.start_thread();

        REQUIRE(rec->waitFor("a", 1, LONG_TIMEOUT));
        settle();
        CHECK(rec->count("a") == 1);
        CHECK(rec->last_payload["a"] == 1234);
    }
}

TEST_CASE("TaskScheduler repeats a short interval task", "[utils][task_scheduler]")
{
    auto rec = listen<SchedEventB>("b");
    {
        satdump::TaskScheduler sched;
        sched.add_task("unit_test_b", std::make_shared<SchedEventB>(SchedEventB{5}), 0, 1);
        sched.start_thread();

        // Fires immediately, then about once per second
        REQUIRE(rec->waitFor("b", 2, LONG_TIMEOUT));
        settle();
    }
    CHECK(rec->count("b") >= 2);
}

TEST_CASE("TaskScheduler del_task removes a task before it runs", "[utils][task_scheduler]")
{
    auto rec_removed = listen<SchedEventC>("removed");
    auto rec_kept = listen<SchedEventD>("kept");
    {
        satdump::TaskScheduler sched;
        sched.add_task("unit_test_removed", std::make_shared<SchedEventC>(SchedEventC{1}), 0, 3600);
        sched.del_task("unit_test_removed");
        sched.del_task("unit_test_never_added"); // No-op
        sched.add_task("unit_test_kept", std::make_shared<SchedEventD>(SchedEventD{2}), 0, 3600);
        sched.start_thread();

        REQUIRE(rec_kept->waitFor("kept", 1, LONG_TIMEOUT));
        settle();
    }
    CHECK(rec_removed->count("removed") == 0);
    CHECK(rec_kept->count("kept") == 1);
}

TEST_CASE("TaskScheduler add_task with an existing name replaces the task", "[utils][task_scheduler]")
{
    auto rec_old = listen<SchedEventE>("old");
    auto rec_new = listen<SchedEventF>("new");
    {
        satdump::TaskScheduler sched;
        sched.add_task("unit_test_same_name", std::make_shared<SchedEventE>(SchedEventE{1}), 0, 3600);
        sched.add_task("unit_test_same_name", std::make_shared<SchedEventF>(SchedEventF{99}), 0, 3600);
        sched.start_thread();

        REQUIRE(rec_new->waitFor("new", 1, LONG_TIMEOUT));
        settle();
    }
    CHECK(rec_old->count("old") == 0);
    CHECK(rec_new->count("new") == 1);
    CHECK(rec_new->last_payload["new"] == 99);
}

// Stopping used to set `running` and notify without the mutex, so the wakeup was lost if it came
// between the thread checking its wait predicate and starting to wait, and stopping then blocked
// until the next task was due, here an hour away (#185). The ctest timeout catches a hang.
// The window is very small: master's scheduler passed 5000 iterations of this loop, so this test
// guards against slow stopping in general rather than reliably catching that race.
TEST_CASE("TaskScheduler stops at once while waiting for a far away task", "[utils][task_scheduler]")
{
    auto rec = listen<SchedEventJ>("far");
    time_t now = time(nullptr);
    for (int i = 0; i < 200; i++)
    {
        auto start = std::chrono::steady_clock::now();
        {
            satdump::TaskScheduler sched;
            sched.add_task("unit_test_far", std::make_shared<SchedEventJ>(SchedEventJ{i}), now, 3600);
            sched.start_thread();
            if (i % 2)
                std::this_thread::yield();
        }
        REQUIRE(std::chrono::steady_clock::now() - start < std::chrono::seconds(5));
    }
    CHECK(rec->count("far") == 0);
}

// exitSatDump() stops the scheduler, waiting for the task in progress, so that no task runs while
// the program is torn down (#486)
TEST_CASE("TaskScheduler stop waits for the running task and runs no more", "[utils][task_scheduler]")
{
    struct Gate
    {
        std::mutex mtx;
        std::condition_variable cv;
        bool started = false;
        bool done = false;
        int runs = 0;
    };
    auto gate = std::make_shared<Gate>();
    satdump::eventBus->register_handler<SchedEventK>(
        [gate](SchedEventK)
        {
            {
                std::lock_guard<std::mutex> l(gate->mtx);
                gate->started = true;
                gate->runs++;
            }
            gate->cv.notify_all();
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            std::lock_guard<std::mutex> l(gate->mtx);
            gate->done = true;
        });

    satdump::TaskScheduler sched;
    // Due at once, and again every second
    sched.add_task("unit_test_stop", std::make_shared<SchedEventK>(SchedEventK{0}), 0, 1);
    sched.start_thread();
    {
        std::unique_lock<std::mutex> l(gate->mtx);
        REQUIRE(gate->cv.wait_for(l, LONG_TIMEOUT, [&] { return gate->started; }));
    }

    sched.stop();
    {
        std::lock_guard<std::mutex> l(gate->mtx);
        CHECK(gate->done);
        CHECK(gate->runs == 1);
    }

    // Stopping again, then destroying, is harmless, and nothing runs any more
    sched.stop();
    std::this_thread::sleep_for(std::chrono::milliseconds(1500));
    std::lock_guard<std::mutex> l(gate->mtx);
    CHECK(gate->runs == 1);
}

// A task may stop the scheduler, e.g. through exit() and exitSatDump(), or the crash handler
// calling exit() on the thread that crashed. That must neither deadlock (the thread cannot join
// itself) nor leave the thread using freed memory.
TEST_CASE("TaskScheduler stop can be called repeatedly from within a task", "[utils][task_scheduler]")
{
    auto flag = std::make_shared<Flag>();
    satdump::TaskScheduler sched;
    satdump::TaskScheduler *raw = &sched;
    satdump::eventBus->register_handler<SchedEventL>(
        [flag, raw](SchedEventL e)
        {
            if (e.payload != 1)
                return;
            raw->stop();
            raw->stop();
            raw->stop();
            flag->raise();
        });
    sched.add_task("unit_test_stop_in_task", std::make_shared<SchedEventL>(SchedEventL{1}), 0, 1);
    sched.start_thread();

    REQUIRE(flag->wait(LONG_TIMEOUT));
    // Then stopped and destroyed from this thread, which waits for the thread to exit
    sched.stop();
}

TEST_CASE("TaskScheduler can be stopped from a task, then destroyed from another thread", "[utils][task_scheduler]")
{
    auto flag = std::make_shared<Flag>();
    auto runs = std::make_shared<std::atomic<int>>(0);
    auto sched = std::make_unique<satdump::TaskScheduler>();
    satdump::TaskScheduler *raw = sched.get();
    satdump::eventBus->register_handler<SchedEventM>(
        [flag, runs, raw](SchedEventM e)
        {
            if (e.payload != 2)
                return;
            (*runs)++;
            raw->stop();
            flag->raise();
            // Still running when the scheduler is destroyed: the destructor must wait for it
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
        });
    // Due at once, then every second, but must not run again once stopped
    sched->add_task("unit_test_stop_then_destroy", std::make_shared<SchedEventM>(SchedEventM{2}), 0, 1);
    sched->start_thread();

    REQUIRE(flag->wait(LONG_TIMEOUT));
    sched.reset();
    std::this_thread::sleep_for(std::chrono::milliseconds(1500));
    CHECK(*runs == 1);
}

TEST_CASE("TaskScheduler can be destroyed from within its own task", "[utils][task_scheduler]")
{
    auto flag = std::make_shared<Flag>();
    auto holder = std::make_shared<std::unique_ptr<satdump::TaskScheduler>>(std::make_unique<satdump::TaskScheduler>());
    satdump::eventBus->register_handler<SchedEventN>(
        [flag, holder](SchedEventN e)
        {
            if (e.payload != 3)
                return;
            holder->reset(); // What exitSatDump() does, when exit() is called from a task
            flag->raise();
        });
    (*holder)->add_task("unit_test_destroy_in_task", std::make_shared<SchedEventN>(SchedEventN{3}), 0, 1);
    (*holder)->start_thread();

    REQUIRE(flag->wait(LONG_TIMEOUT));
    CHECK(*holder == nullptr);
    // The detached thread exits on its own once the task returns, without touching the freed
    // scheduler (a sanitizer build would report it otherwise)
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
}

#ifndef _WIN32
namespace
{
    satdump::TaskScheduler *exit_test_sched = nullptr;

    // Like exitSatDump(): stops and destroys the scheduler, from an atexit() handler
    void exitTestHandler()
    {
        exit_test_sched->stop();
        exit_test_sched->stop();
        delete exit_test_sched;
        exit_test_sched = nullptr;
    }
} // namespace

// exit() from a task (or the crash handler on that thread) must terminate the process. A child
// process tries it, as exit() ends the test program otherwise
TEST_CASE("TaskScheduler lets a task call exit()", "[utils][task_scheduler]")
{
    // The child's exit() flushes the output buffers it inherited, so write out the test output
    // buffered so far first, or the child repeats it (breaking e.g. the JUnit reporter's XML)
    std::cout.flush();
    std::cerr.flush();
    std::clog.flush();
    std::fflush(nullptr);

    pid_t pid = fork();
    REQUIRE(pid >= 0);
    if (pid == 0)
    {
        // Child: only this thread exists now. Give up if exit() hangs, so the test fails instead
        alarm(20);
        exit_test_sched = new satdump::TaskScheduler();
        std::atexit(exitTestHandler);
        satdump::eventBus->register_handler<SchedEventO>([](SchedEventO e) { std::exit(e.payload); });
        exit_test_sched->add_task("unit_test_exit", std::make_shared<SchedEventO>(SchedEventO{42}), 0, 3600);
        exit_test_sched->start_thread();
        std::this_thread::sleep_for(std::chrono::seconds(30));
        _exit(1); // exit() was never called
    }

    int status = 0;
    pid_t r = 0;
    for (int i = 0; i < 300 && (r = waitpid(pid, &status, WNOHANG)) == 0; i++)
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    if (r == 0)
    {
        kill(pid, SIGKILL);
        waitpid(pid, &status, 0);
    }
    REQUIRE(r == pid);
    REQUIRE(WIFEXITED(status));
    CHECK(WEXITSTATUS(status) == 42);
}
#endif

TEST_CASE("TaskScheduler destructor without start_thread is safe", "[utils][task_scheduler]")
{
    auto rec = listen<SchedEventH>("unstarted");
    {
        satdump::TaskScheduler sched;
        sched.add_task("unit_test_unstarted", std::make_shared<SchedEventH>(SchedEventH{0}), 0, 1);
    }
    CHECK(rec->count("unstarted") == 0);
}

// task_scheduler.cpp used to compare against `wait_began - next_run` instead of
// `next_run - wait_began`, which is always true for future tasks, so the scheduler slept until the
// *last* future task in map order rather than the earliest one (#186). Here the task due in ~1 s
// would be shadowed by one due in an hour. Waits are now also capped at 1 s, which would hide that
// bug, so this test also passes with the comparison reverted.
TEST_CASE("TaskScheduler runs the earliest future task when several are pending", "[utils][task_scheduler]")
{
    auto rec = listen<SchedEventG>("soon");
    {
        satdump::TaskScheduler sched;
        time_t now = time(nullptr);
        // Names chosen so the soon task sorts first in the std::map
        sched.add_task("unit_test_1_soon", std::make_shared<SchedEventG>(SchedEventG{1}), now - 99, 100);
        sched.add_task("unit_test_2_late", std::make_shared<SchedEventI>(SchedEventI{2}), now, 3600);
        sched.start_thread();

        CHECK(rec->waitFor("soon", 1, std::chrono::milliseconds(3000)));
        settle();
    }
}

// The thread used to hold task_mtx while it ran a task, and add_task/del_task take it, so a task
// that scheduled or removed a task deadlocked the scheduler thread (#187)
TEST_CASE("TaskScheduler lets a task add and remove tasks", "[utils][task_scheduler]")
{
    auto rec = listen<SchedEventQ>("added");
    auto flag = std::make_shared<Flag>();
    auto runs = std::make_shared<std::atomic<int>>(0);
    satdump::TaskScheduler sched;
    satdump::TaskScheduler *raw = &sched;
    satdump::eventBus->register_handler<SchedEventP>(
        [flag, runs, raw](SchedEventP e)
        {
            if (e.payload != 7)
                return;
            (*runs)++;
            // Removes itself, so it does not run again even though it is due every second
            raw->del_task("unit_test_self_removing");
            raw->add_task("unit_test_added_by_task", std::make_shared<SchedEventQ>(SchedEventQ{8}), 0, 3600);
            flag->raise();
        });
    sched.add_task("unit_test_self_removing", std::make_shared<SchedEventP>(SchedEventP{7}), 0, 1);
    sched.start_thread();

    REQUIRE(flag->wait(LONG_TIMEOUT));
    // The task added from within the task runs too, so the thread is not stuck
    REQUIRE(rec->waitFor("added", 1, LONG_TIMEOUT));
    CHECK(rec->last_payload["added"] == 8);
    std::this_thread::sleep_for(std::chrono::milliseconds(1500));
    CHECK(*runs == 1);
    CHECK(rec->count("added") == 1);
}

// A task replaced from within its own handler keeps the last_run it was given. It must not be
// marked as just run, which would push it back by a whole interval (#187)
TEST_CASE("TaskScheduler keeps the timing of a task that replaces itself", "[utils][task_scheduler]")
{
    SECTION("Replaced by an overdue task")
    {
        auto rec = listen<SchedEventR>("overdue");
        satdump::TaskScheduler sched;
        satdump::TaskScheduler *raw = &sched;
        satdump::eventBus->register_handler<SchedEventR>(
            [raw](SchedEventR e)
            {
                // Replaced by a new event that is already due, then due again only in an hour
                if (e.payload == 1)
                    raw->add_task("unit_test_replaced_overdue", std::make_shared<SchedEventR>(SchedEventR{2}), 0, 3600);
            });
        sched.add_task("unit_test_replaced_overdue", std::make_shared<SchedEventR>(SchedEventR{1}), 0, 3600);
        sched.start_thread();

        REQUIRE(rec->waitFor("overdue", 2, std::chrono::milliseconds(5000)));
        CHECK(rec->last_payload["overdue"] == 2);
        std::this_thread::sleep_for(std::chrono::milliseconds(1500));
        CHECK(rec->count("overdue") == 2);
    }

    SECTION("Replaced with the same event, due again soon")
    {
        auto rec = listen<SchedEventS>("soon_again");
        satdump::TaskScheduler sched;
        satdump::TaskScheduler *raw = &sched;
        auto evt = std::make_shared<SchedEventS>(SchedEventS{3});
        auto runs = std::make_shared<std::atomic<int>>(0);
        satdump::eventBus->register_handler<SchedEventS>(
            [raw, evt, runs](SchedEventS e)
            {
                // Same event and interval, but due again in about 2 s instead of in an hour
                if (e.payload == 3 && ++(*runs) == 1)
                    raw->add_task("unit_test_replaced_soon", evt, time(nullptr) - 3598, 3600);
            });
        sched.add_task("unit_test_replaced_soon", evt, 0, 3600);
        sched.start_thread();

        REQUIRE(rec->waitFor("soon_again", 2, std::chrono::milliseconds(8000)));
        std::this_thread::sleep_for(std::chrono::milliseconds(1500));
        CHECK(rec->count("soon_again") == 2);
    }
}
