"""Stand-in for Claude and ElevenLabs, for testing src/talk without keys or cost:

    python mock_services.py 8123        then: talk_test.exe --at http://127.0.0.1:8123 "follow me"

Checks every request the way the real API would (headers, the order of messages, a result for
every order) and answers by keyword: "follow", "attack", "sails", "silent", "refuse", "broken".
"""
import json
import math
import re
import struct
import sys
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

last_prefix = []  # messages of the last request, to check that the conversation only ever grows


def check_messages(messages):
    assert messages and messages[0]["role"] == "user"
    open_calls = []
    for i, m in enumerate(messages):
        assert m["role"] == ("user" if i % 2 == 0 else "assistant"), f"message {i} has the wrong role"
        blocks = m["content"] if isinstance(m["content"], list) else [{"type": "text", "text": m["content"]}]
        assert blocks, f"message {i} is empty"
        if m["role"] == "assistant":
            open_calls = [b["id"] for b in blocks if b["type"] == "tool_use"]
        else:
            results = [b["tool_use_id"] for b in blocks if b["type"] == "tool_result"]
            assert results == open_calls, f"message {i}: results {results} for calls {open_calls}"
            kinds = [b["type"] for b in blocks]
            assert kinds == sorted(kinds, key=lambda k: k != "tool_result"), "results have to come first"


def answer(body):
    global last_prefix
    messages = body["messages"]
    check_messages(messages)
    if len(messages) > 1 and last_prefix:
        n = min(len(last_prefix), len(messages))
        assert messages[:n] == last_prefix[:n], "an earlier message was changed"
    last_prefix = messages
    content = messages[-1]["content"]
    said = " ".join(b["text"] for b in content if b["type"] == "text").rsplit("The captain says:", 1)[-1].lower()
    if any("has been quiet for a while" in b.get("text", "") for b in content):
        said = "(unasked) " + said.split("on the crew's mind:")[-1]
    errors = [b for b in content if b.get("is_error")]
    call = lambda name, args: {"type": "tool_use", "id": f"toolu_{len(messages)}", "name": name, "input": args}
    text = lambda t: {"type": "text", "text": t}
    out = [{"type": "thinking", "thinking": "", "signature": f"sig{len(messages)}=="}]
    stop = "end_turn"
    if errors:
        out.append(text("2|Can't, Captain. " + errors[0]["content"]))
    elif said.startswith("(unasked)"):
        out.append(text("2|Cap'n, about me wages..." if "paid" in said else "1|Ye look pale, Cap'n. Fruit, that's what ye need."))
    elif not said.strip():
        out.append(text("1|That's done."))
    elif "follow" in said:
        out += [text("1|[laughs] Aye, Captain — I’m with you.\n2|Me too."), call("order_crew", {"sailors": [1, 2], "order": "follow"})]
        stop = "tool_use"
    elif "attack" in said:
        out += [text("Only a note."), call("order_crew", {"sailors": [2], "order": "attack_target"})]
        stop = "tool_use"
    elif "roast" in said:
        out += [text("1|Aye, meat on the fire."), call("use_container", {"sailor": 1, "container": 4, "put": [{"item": "Raw Meat", "amount": 10}, {"item": "Wood", "amount": 0}], "take": [], "fire": "light"})]
        stop = "tool_use"
    elif "gather" in said:
        out += [text("2|Off I go."), call("gather", {"sailor": 2, "what": "wood"})]
        stop = "tool_use"
    elif "closer" in said:
        out += [text("1|Right behind ye."), call("order_crew", {"sailors": [1], "order": "come_closer"})]
        stop = "tool_use"
    elif "man the" in said:
        out += [text("2|To the sail."), call("man_station", {"sailor": 2, "station": 7})]
        stop = "tool_use"
    elif "sails" in said:
        out += [call("set_sails", {"sails": "open"})]  # without a word, so it has to ask again
        stop = "tool_use"
    elif "refuse" in said:
        out, stop = [], "refusal"
    elif "silent" in said:
        out.append(text("A note to itself.\n\n1|Quiet type, me."))
    else:
        out.append(text("2|Fine weather for it, Captain."))
    return {"id": "msg_1", "type": "message", "role": "assistant", "model": body["model"], "content": out, "stop_reason": stop,
            "usage": {"input_tokens": 100, "cache_creation_input_tokens": 50, "cache_read_input_tokens": 900, "output_tokens": 40}}


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *args):
        pass

    def reply(self, status, body, kind="application/json"):
        data = body if isinstance(body, bytes) else json.dumps(body).encode()
        self.send_response(status)
        self.send_header("Content-Type", kind)
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def do_GET(self):
        assert self.path.startswith("/v2/voices?") and self.headers["xi-api-key"]
        print("voices listed", flush=True)
        voice = lambda i, g: {"voice_id": f"voice{i}", "name": f"V{i}", "category": "premade", "labels": {"gender": g}}
        self.reply(200, {"voices": [voice(1, "female"), voice(2, "male"), voice(3, "male")], "has_more": False, "total_count": 3})

    def do_POST(self):
        raw = self.rfile.read(int(self.headers["Content-Length"]))
        try:
            if self.path == "/v1/messages":
                assert self.headers["x-api-key"] and self.headers["anthropic-version"] == "2026-10-21"
                body = json.loads(raw)
                if "broken" in json.dumps(body["messages"][-1]):
                    return self.reply(400, {"type": "error", "error": {"type": "invalid_request_error", "message": "made to fail"}})
                def strict(schema):  # every object, nested ones too, as strict tools want them
                    if schema.get("type") == "object":
                        assert schema["additionalProperties"] is False
                        assert isinstance(schema["required"], list) and set(schema["required"]) == set(schema["properties"])
                        for p in schema["properties"].values(): strict(p)
                    if schema.get("type") == "array": strict(schema["items"])
                for tool in body["tools"]:
                    assert tool["strict"]
                    strict(tool["input_schema"])
                assert body["output_config"] == {"effort": "low"} and body["cache_control"] == {"type": "ephemeral"}
                assert body["system"][0]["cache_control"] == {"type": "ephemeral", "ttl": "1h"}
                out = answer(body)
                print(f"claude: {len(body['messages'])} messages ok, stop {out['stop_reason']}", flush=True)
                return self.reply(200, out)
            if self.path == "/v1/speech-to-text":
                fields = dict(re.findall(rb'name="(\w+)"\r\n\r\n(.*?)\r\n--', raw, re.S))
                audio = re.search(rb'name="file".*?\r\n\r\n(.*)\r\n--', raw, re.S).group(1)
                assert fields[b"model_id"] and fields[b"file_format"] == b"pcm_s16le_16" and len(audio) % 2 == 0
                samples = struct.unpack(f"<{len(audio) // 2}h", audio)
                loud = math.sqrt(sum(s * s for s in samples) / len(samples))
                print(f"heard {len(samples) / 16000:.2f} s, loudness {loud:.0f}", flush=True)
                return self.reply(200, {"language_code": "en", "text": "Follow me, please.", "words": []})
            match = re.fullmatch(r"/v1/text-to-speech/(\w+)/stream\?output_format=pcm_24000", self.path)
            assert match, self.path
            body = json.loads(raw)
            print(f"spoken by {match[1]}: {body['text'].encode('ascii', 'replace').decode()}", flush=True)
            tone = b"".join(struct.pack("<h", int(1500 * math.sin(i * 0.06))) for i in range(12000))
            self.reply(200, tone, "audio/pcm")
        except AssertionError as e:
            print("WRONG:", e, flush=True)
            self.reply(400, {"error": {"message": f"wrong request: {e}"}})


ThreadingHTTPServer(("127.0.0.1", int(sys.argv[1]) if len(sys.argv) > 1 else 8123), Handler).serve_forever()
