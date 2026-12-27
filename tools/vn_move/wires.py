"""One shape for the requests of every head: Anthropic's messages, chat completions (Mistral, the router on b6f9802) and
responses (OpenAI, the router). The proof reads and answers a request in Anthropic's shape, whoever it was meant for.
"""

from __future__ import annotations

import json

KINDS = {"/v1/messages": "messages", "/chat/completions": "chat", "/v1/responses": "responses"}


def kind_of(path: str) -> str | None:
    """Which wire an address speaks; None: it is no model request."""
    return next((kind for end, kind in KINDS.items() if path.split("?")[0].endswith(end)), None)


def text_of(content) -> str:
    if isinstance(content, str):
        return content
    return " ".join(str(c.get("text", "")) for c in content or [] if isinstance(c, dict))


def _parts(content) -> list[dict]:
    """A message's texts, each a part of its own as the head sees them; a picture is only named."""
    if isinstance(content, str):
        return [{"type": "text", "text": content}] if content else []
    out = []
    for c in content or []:
        if "text" in c:
            out.append({"type": "text", "text": str(c["text"])})
        elif c.get("type"):
            out.append({"type": "image"})
    return out


def _chat(j: dict) -> list[dict]:
    out = []
    for m in j.get("messages") or []:
        if m["role"] == "tool":
            out.append({"role": "user", "content": [{"type": "tool_result", "content": text_of(m.get("content"))}]})
            continue
        calls = [{"type": "tool_use", "name": c["function"]["name"]} for c in m.get("tool_calls") or []]
        out.append({"role": m["role"], "content": _parts(m.get("content")) + calls})
    return out


def _responses(j: dict) -> list[dict]:
    inp = j.get("input")
    out = []
    for item in [{"role": "user", "content": inp}] if isinstance(inp, str) else inp or []:
        if item.get("type") == "function_call":
            out.append({"role": "assistant", "content": [{"type": "tool_use", "name": item.get("name")}]})
        elif item.get("type") == "function_call_output":
            out.append({"role": "user", "content": [{"type": "tool_result", "content": text_of(item.get("output"))}]})
        elif "role" in item:
            out.append({"role": item["role"], "content": _parts(item.get("content"))})
    return out


def _tools(j: dict) -> list[dict]:
    named = [t.get("function") or t for t in j.get("tools") or []]
    return [{"name": f["name"], "input_schema": f.get("parameters") or {}} for f in named if f.get("name")]


def read(kind: str, j: dict) -> dict:
    """The request in Anthropic's shape: model, system, messages, tools with their schemas; `json`: it wants JSON back."""
    if kind == "messages":
        wants = bool(j.get("output_format") or (j.get("output_config") or {}).get("format"))
        return {**j, "json": wants}
    messages = _chat(j) if kind == "chat" else _responses(j)
    system = [text_of(m["content"]) for m in messages if m["role"] in ("system", "developer")]
    if j.get("instructions"):
        system.insert(0, j["instructions"])
    form = j.get("response_format") or (j.get("text") or {}).get("format") or {}
    return {
        "model": j.get("model"),
        "system": "\n".join(system),
        "messages": [m for m in messages if m["role"] in ("user", "assistant")],
        "tools": _tools(j),
        "json": form.get("type", "text") != "text",
    }


def answer(kind: str, model: str | None, content: list[dict], tokens: int) -> dict:
    """`content`: one text or one tool call in Anthropic's shape, as this wire says it."""
    part = content[0]
    call = part if part["type"] == "tool_use" else None
    text = "" if call else part["text"]
    if kind == "messages":
        usage = {"input_tokens": tokens, "output_tokens": 10, "cache_read_input_tokens": 0,
                 "cache_creation_input_tokens": 0}  # fmt: skip
        return {"id": "msg_1", "type": "message", "role": "assistant", "model": model, "content": content,
                "stop_reason": "tool_use" if call else "end_turn", "stop_sequence": None, "usage": usage}  # fmt: skip
    if kind == "chat":
        m: dict = {"role": "assistant", "content": text}
        if call:
            f = {"name": call["name"], "arguments": json.dumps(call["input"])}
            m["tool_calls"] = [{"id": call["id"][-9:], "type": "function", "function": f}]
        usage = {"prompt_tokens": tokens, "completion_tokens": 10, "total_tokens": tokens + 10}
        choice = {"index": 0, "message": m, "finish_reason": "tool_calls" if call else "stop"}
        return {"id": "c1", "object": "chat.completion", "model": model, "choices": [choice], "usage": usage}
    if call:
        item = {"type": "function_call", "id": "fc_1", "call_id": call["id"], "name": call["name"],
                "arguments": json.dumps(call["input"])}  # fmt: skip
    else:
        said = {"type": "output_text", "text": text, "annotations": []}
        item = {"type": "message", "id": "m_1", "role": "assistant", "status": "completed", "content": [said]}
    usage = {"input_tokens": tokens, "output_tokens": 10, "total_tokens": tokens + 10}
    return {"id": "resp_1", "object": "response", "status": "completed", "model": model, "output": [item],
            "usage": usage}  # fmt: skip
