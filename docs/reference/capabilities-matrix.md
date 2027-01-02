# Provider capability matrix

Generated from the model catalog code (`lib/core/src/model_catalog.cpp`) over
recorded `/v1/models` fixtures, so it cannot drift from what the device
actually classifies. Do not edit by hand: re-run
`GOLDEN_UPDATE=1 pio test -e native -f test_capabilities_matrix`.

A cell is `yes` when at least one of that provider's live models carries the
role or capability. `source` is `api` when the provider's models endpoint
supplies capability fields, `heuristic` when the device infers them from the
model id family.

| Provider | Orchestrator | Sub-agent | Embedding | Vision | STT | TTS | Image | Tools | Streaming | Source |
|---|---|---|---|---|---|---|---|---|---|---|
| openai | yes | yes | yes | yes | yes | yes | yes | yes | yes | heuristic |
| anthropic | yes | yes | no | yes | no | no | no | yes | yes | api |
| mistral | yes | yes | yes | yes | yes | yes | no | yes | yes | api |
| zai | yes | yes | no | no | no | no | no | yes | yes | heuristic |
| cumulo | per upstream | per upstream | per upstream | per upstream | per upstream | per upstream | per upstream | per upstream | per upstream | router |

Cumulo Nimbus is a router: each role inherits the capabilities of the upstream
chosen for it (the model id is `<upstream>/<model>`), so its row is the union of
whichever upstreams the admin enables.

## Memory embeddings

Which providers the device can embed long-term memories with (Memory >
Embedding model). Generated from the embeddings route table and request
builder (`lib/core/include/nimbus/orch/embedding.h`), so each row shows the
request the device really sends. `Width` says what sets the vector width:
`Dimensions` when the request carries the saved Dimensions, `model` when the
provider has no width field and the model's own width comes back
(mistral-embed: 1024), so Dimensions must equal it. A vector of any other
width is refused, never truncated.

| Provider | Memory embeddings | Endpoint | Request fields | Width |
|---|---|---|---|---|
| cumulo | yes | `/router/openai/v1/embeddings` (router key) | `model`, `input`, `dimensions`, `encoding_format` | Dimensions |
| openai | yes | `/v1/embeddings` | `model`, `input`, `dimensions`, `encoding_format` | Dimensions |
| anthropic | no | - | - | - |
| mistral | yes | `/v1/embeddings` | `model`, `input` | model |
| zai | no | - | - | - |

## Web search, pictures and voice

What each key does on the Abilities page. Generated from the ability table
(`lib/core/src/orch_ability_route.cpp`). A second model is tried only when the
provider says that the first one is not there. With several keys a search goes to
Tavily, Mistral, Z.ai, OpenAI, Anthropic, then Cumulo Nimbus, and a picture to
OpenAI, then Cumulo Nimbus, unless you choose one on the page. A key that its
provider refused is passed by while another one can do it; a choice stays. Cumulo
Nimbus does what its own list names (`GET /router/abilities`).

| Provider | Web search | Make pictures | Listen | Speak |
|---|---|---|---|---|
| cumulo | by its list | by its list | by its list | by its list |
| openai | `gpt-6-luna` | `gpt-image-2.5-flare`, then `gpt-image-2.6-flare` | `gpt-transcribe`, then `gpt-4o-mini-transcribe` | `gpt-audio-1.5` |
| anthropic | `claude-haiku-5-5` | no | no | no |
| mistral | `mistral-medium-latest` | no | `voxtral-mini-latest` | `voxtral-mini-tts-latest` |
| zai | `glm-5.3-flash` | no | no | no |
| tavily | yes | no | no | no |

## Files for a sub-agent

What the new engine can give a sub-agent, by the provider and the model that runs it.
Generated from the function that decides it for each start
(`lib/harness/src/plain_helper_files.cpp`). Behind Cumulo Nimbus the model's own
provider decides. What a provider cannot take starts nothing there.

| Provider | Model | Texts | JPEG, PNG | WebP, still GIF | PDF | A PDF beside a photo |
|---|---|---|---|---|---|---|
| cumulo | `openai/gpt-5.6-luna` | yes | yes | yes | yes | yes |
| cumulo | `anthropic/claude-haiku-5-5` | yes | yes | yes | yes | yes |
| cumulo | `mistral/mistral-large-4` | yes | yes | yes | no | no |
| cumulo | `zai/glm-5.3-flash` | yes | yes | no | yes | no |
| openai | `gpt-5.6-luna` | yes | yes | yes | yes | yes |
| anthropic | `claude-haiku-5-5` | yes | yes | yes | yes | yes |
| mistral | `mistral-large-4` | yes | yes | yes | no | no |
| zai | `glm-5.3-flash` | yes | yes | no | yes | no |
| zai | `glm-5.3` | yes | no | no | no | no |
| custom | `my-model` | yes | no | no | no | no |
