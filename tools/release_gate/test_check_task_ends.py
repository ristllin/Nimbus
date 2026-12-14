"""Tests of check_task_ends.py (lane E2-M1): the tree passes, and each rule catches its fault."""

import check_task_ends as cte


def test_the_tree_passes():
    assert cte.main() == 0


def test_a_worker_that_deletes_itself_fails():
    code = 'static void w(void*) { run(); vTaskDelete(nullptr); }\nvoid go() { xTaskCreate(w, "w", 4096, nullptr, 1, nullptr); }'
    bad, _ = cte.check_source("src/agent/x.cpp", code)
    assert any("deletes itself" in b for b in bad)
    assert any("neither ends" in b for b in bad)
    assert cte.check_source(
        "src/agent/x.cpp", code.replace("vTaskDelete(NULL)", "x").replace("vTaskDelete(nullptr)", "")
    )[0]


def test_null_and_zero_forms_fail_too():
    for form in ("vTaskDelete(NULL)", "vTaskDelete( 0 )"):
        assert cte.check_source("lib/core/src/x.cpp", f"void f() {{ {form}; }}")[0]


def test_the_reaper_itself_may_delete_by_handle():
    assert cte.check_source(cte.REAPER, "void reap(void* h) { vTaskDelete(h); }")[0] == []


def test_a_parked_worker_and_an_endless_loop_pass():
    code = (
        'static void w(void*) { run(); nimbus::sysreap::endThisTask(); }\n'
        'static void loopT(void*) { for (;;) { step(); } }\n'
        'void go() { xTaskCreate(w, "w", 4096, nullptr, 1, nullptr); '
        'xTaskCreatePinnedToCore(loopT, "l", 4096, nullptr, 1, nullptr, 0); }'
    )
    bad, checked = cte.check_source("src/agent/x.cpp", code)
    assert bad == [] and len(checked) == 2


def test_a_task_function_that_returns_fails():
    code = 'static void w(void*) { while (true) { if (done()) return; } }\nvoid go() { xTaskCreate(w, "w", 4096, nullptr, 1, nullptr); }'
    assert cte.check_source("src/agent/x.cpp", code)[0]
    code2 = 'static void w(void*) { run(); }\nvoid go() { xTaskCreate(w, "w", 4096, nullptr, 1, nullptr); }'
    assert cte.check_source("src/agent/x.cpp", code2)[0]


def test_a_comment_mentioning_the_call_does_not_count():
    assert cte.check_source("src/agent/x.cpp", "// vTaskDelete(nullptr) is gone\nvoid f() {}")[0] == []
