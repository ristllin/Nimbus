"""Lane E2-PAGE1: the page's script names only what exists and drops no error unseen (check_page_script.py)."""

from __future__ import annotations

import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import check_page_script as c  # noqa: E402

PAGE = '<div id=a></div><button id="b" onclick="go(event)">Go</button>'
BASE = "const $=id=>document.getElementById(id);function go(e){}\n"


def scan(js: str, html: str = PAGE) -> "list[str]":
    return c.findings(html, BASE + js)


def test_both_engines_pages_are_clean():
    assert c.main([]) == 0


def test_the_fault_of_640_is_found_where_it_stood():
    """The line as it was at v6.4.1: `tc` was removed, its last reader was not."""
    html, js = c.gen_web_page.bodies(2)
    good = "if(d.touchCap){const w=$('tchCalWrap');"
    assert js.count(good) == 1
    found = c.findings(html, js.replace(good, "if(tc&&d.touchCap){const w=$('tchCalWrap');"))
    assert len(found) == 1 and found[0].endswith("undeclared name: tc")


def test_an_undeclared_name_is_found_in_every_position():
    for js in (
        "function f(){return missing;}",
        "missing=1;",
        "$('a').onclick=()=>missing();",
        "const o={missing};",
        "{let missing=1;} missing;",
        "function f(){if(1){const missing=2;}return missing;}",
        "(()=>{const missing=1;})();(()=>{missing;})();",
    ):
        assert [f.split(": ", 1)[1] for f in scan(js)] == ["undeclared name: missing"], js


def test_declared_names_and_member_names_pass():
    assert not scan(
        "f();function f({a,b:[c],...d}={},x=1){for(const k of [a,c,d,x])console.log(k);l:for(;;)break l;return arguments;}\n"
        "class K{m(){return K;}} var h=1;{var h2=h;} h2; const o={h,missing:1,g(){return this.missing;}};o.missing;\n"
        "if(typeof missing==='function')o.x=1;try{f();}catch(e){_quiet(e);}function _quiet(e){}\n"
    )


def test_a_handler_attribute_is_read_too():
    assert scan("", '<button id=a onclick="gone()">x</button>')[0].startswith(
        "0: undeclared name in a handler of the page: gone"
    )


def test_an_element_that_exists_nowhere_is_found_and_one_the_script_makes_passes():
    assert scan("$('nope').textContent='';")[0].endswith("no element: $('nope') is used, and the page has no such id")
    assert not scan("const e=document.createElement('p');e.id='made';$('made').x=1;$('a').x=1;$('nope')?.remove();")


def test_a_catch_that_drops_its_error_is_found():
    for js in ("try{go();}catch(e){}", "try{go();}catch{}", "try{go();}catch(e){$('a').x=1;}"):
        assert "swallowed" in scan(js)[0], js
    assert not scan("try{go();}catch(e){go(e);}")


def test_a_syntax_error_and_a_missing_node_fail():
    assert "SyntaxError" in scan("function (")[0]
    path = os.environ["PATH"]
    try:
        os.environ["PATH"] = "/nowhere"
        assert scan("") == ["node is not installed: the page's script was not checked"]
    finally:
        os.environ["PATH"] = path
