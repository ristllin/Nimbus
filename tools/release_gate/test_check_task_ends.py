"""Tests of check_task_ends.py (lane E2-M1, round 2 finding D): the tree passes, and every form of the fault fails."""

import pytest

import check_task_ends as cte

GOOD = "static void w(void*) { run(); nimbus::sysreap::endThisTask(); }\n"


def bad(code, path="src/agent/x.cpp"):
    return cte.check_source(path, code)[0]


def test_the_tree_passes():
    assert cte.main([]) == 0


@pytest.mark.parametrize(
    "call",
    [
        "vTaskDelete(nullptr)",
        "vTaskDelete(NULL)",
        "vTaskDelete( 0 )",
        "vTaskDelete(xTaskGetCurrentTaskHandle())",
        "vTaskDelete(g_task)",
        "vTaskDeleteWithCaps(h)",
    ],
)
def test_any_delete_outside_the_reaper_fails(call):
    assert bad(f"void f() {{ {call}; }}")


def test_the_reaper_itself_may_delete_by_handle():
    assert bad("void reap(void* h) { vTaskDelete(h); }", cte.REAPER) == []


@pytest.mark.parametrize(
    "create",
    [
        'xTaskCreate(w, "w", 4096, nullptr, 1, nullptr)',
        'xTaskCreatePinnedToCore(w, "w", 4096, nullptr, 1, nullptr, 0)',
        'xTaskCreateStatic(w, "w", 4096, nullptr, 1, stk, &tcb)',
        'xTaskCreateStaticPinnedToCore(w, "w", 4096, nullptr, 1, stk, &tcb, 0)',
        'xTaskCreatePinnedToCoreWithCaps(w, "w", 4096, nullptr, 1, nullptr, 0, MALLOC_CAP_SPIRAM)',
        'xTaskCreateUniversal(w, "w", 4096, nullptr, 1, nullptr, 0)',
    ],
)
def test_every_create_form_is_checked(create):
    go = f"void go() {{ {create}; }}"
    assert bad(GOOD + go) == []
    assert bad("static void w(void*) { run(); }\n" + go)  # the same worker that simply returns


@pytest.mark.parametrize("arg", ["[](void*) { run(); }", "&w", "A::w", "pick()", "flag ? a : b"])
def test_an_argument_the_guard_cannot_read_fails(arg):
    assert bad(GOOD + f'void go() {{ xTaskCreate({arg}, "w", 4096, nullptr, 1, nullptr); }}')


@pytest.mark.parametrize(
    "body",
    [
        "if (!ready()) return; run(); nimbus::sysreap::endThisTask();",  # an early return beside endThisTask
        "nimbus::sysreap::endThisTask(); run();",  # endThisTask not last
        "if (x) nimbus::sysreap::endThisTask(); run();",  # only on one path
        "for (;;) { if (stop()) break; step(); }",  # an endless loop that can leave
        "while (true) { if (done()) return; }",
        "run();",  # simply returns
    ],
)
def test_a_task_function_that_can_return_fails(body):
    assert bad(f'static void w(void*) {{ {body} }}\nvoid go() {{ xTaskCreate(w, "w", 4096, nullptr, 1, nullptr); }}')


def test_a_parked_worker_and_an_endless_loop_pass():
    code = (
        GOOD + "static void loopT(void*) { for (;;) { step(); } }\n"
        'void go() { xTaskCreate(w, "w", 4096, nullptr, 1, nullptr); '
        'xTaskCreatePinnedToCore(loopT, "l", 4096, nullptr, 1, nullptr, 0); }'
    )
    errs, checked = cte.check_source("src/agent/x.cpp", code)
    assert errs == [] and len(checked) == 2


@pytest.mark.parametrize("use", ["pthread_create(&t, nullptr, f, nullptr);", "std::thread t(f);"])
def test_pthread_and_std_thread_fail(use):
    assert bad(f"void go() {{ {use} }}")


def test_a_comment_or_a_string_mentioning_the_call_does_not_count():
    assert bad('// vTaskDelete(nullptr) is gone\nconst char* s = "/* vTaskDelete(NULL) */";\nvoid f() {}') == []


def test_the_ota_spawners_indirection_is_named_not_skipped():
    code = 'static bool spawn(Ctx* c) { return xTaskCreate(c->fn, c->name, 4096, nullptr, 1, nullptr); }'
    assert bad(code, "src/sys/ota_update.cpp") == []
    assert bad(code, "src/agent/other.cpp")  # the same indirection anywhere else fails


# Final round (Ruling 221 D): the text check has no false positives on legitimate code.
@pytest.mark.parametrize(
    "body",
    [
        "const auto held = []() -> bool { return read(); }; while (held()) wait(); nimbus::sysreap::endThisTask();",
        "struct Guard { int f() { return 1; } } g; run(g.f()); nimbus::sysreap::endThisTask();",
        "for (;;) { switch (next()) { case 1: a(); break; default: break; } }",
        "while (true) { for (int i = 0; i < 3; ++i) { if (x(i)) break; } step(); }",
        "do { step(); } while (1);",
        "while (1) { while (busy()) { if (late()) break; } step(); }",
    ],
)
def test_legitimate_task_functions_pass(body):
    code = f'static void w(void*) {{ {body} }}\nvoid go() {{ xTaskCreate(w, "w", 4096, nullptr, 1, nullptr); }}'
    assert bad(code) == []


@pytest.mark.parametrize(
    "head", ["static void IRAM_ATTR w(void*)", "static void w(void* p) noexcept", "[[noreturn]] static void w(void*)"]
)
def test_an_attribute_or_noexcept_around_the_name_is_read(head):
    code = f'{head} {{ run(); nimbus::sysreap::endThisTask(); }}\nvoid go() {{ xTaskCreate(w, "w", 4096, nullptr, 1, nullptr); }}'
    assert bad(code) == []


def test_a_do_while_that_can_end_fails():
    code = 'static void w(void*) { do { step(); } while (more()); }\nvoid go() { xTaskCreate(w, "w", 4096, nullptr, 1, nullptr); }'
    assert bad(code)
