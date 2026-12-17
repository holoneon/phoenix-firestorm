# Holoneon hybrid-avatar prototype

Base: Firestorm OpenSim at f53430178d1c8a9814fdd787c95004b3b6e07a6c.

## Configure

Launch the viewer from a shell with the following environment variables:
- HOLO_AI_URL: full chat completions endpoint (HTTPS; HTTP loopback only without a token).
- HOLO_AI_MODEL: provider model identifier.
- HOLO_AI_TOKEN: optional bearer token; read only from the process environment.
- HOLO_AI_PROMPT: optional character description.
- HOLO_AI_TOKEN_LIMIT_FIELD: optional `max_completion_tokens` for providers requiring that field instead of `max_tokens`; reply budget is 256 tokens.

Windows PowerShell example (use your own endpoint, model and executable path):

    $env:HOLO_AI_URL = "https://your-provider.example/v1/chat/completions"
    $env:HOLO_AI_MODEL = "your-model"
    $env:HOLO_AI_PROMPT = "You are Fiona Sweet, a friendly virtual world resident."
    $env:HOLO_AI_TOKEN = Read-Host "API token"
    & "C:\path\to\Firestorm.exe"

Never paste the token into GitHub or chat. The token is not stored in saved viewer settings.
A trusted local proxy or OpenAI-compatible provider may be used. The process environment is
not a credential vault; for production use a server-side credential or OS secret store.

## Exercise

Build the OpenSim viewer (the feature is disabled in regular Second Life builds).
Add the new AI Delegate button using Firestorm's toolbar customization. The button is
disabled without configuration or when outside an eligible OpenSim session. Pressed = AI,
unpressed = human. It starts off; typing or sending manually turns it off.
The prototype does not automate movement or manipulate inventory, money or permissions.

Nearby: another avatar types `@Fiona Hello` (replace Fiona with your avatar's first name).
Normal, fully audible chat only. Tell people the delegate is active before testing nearby
chat; their addressed messages and name may be sent to the configured provider.

IM: the first accepted live P2P IM gets a disclosure, not an API call. The other avatar
sends AI OK, then sends a conversational message. AI STOP withdraws consent and invalidates
in-flight responses. Offline messages, group chats, muted senders, system messages, and
history imports are not delegated. If DND, built-in autoresponse, or RLVa is active,
disable it for the prototype.

All AI replies are prefixed [AI]. The viewer ignores messages beginning with this label.
Only one provider request is in flight globally, with a five-second minimum request
interval. Messages arriving during a busy/cooldown window are displayed as normal but
are not queued. Context is in memory only, at most six previous exchanges per conversation,
up to 16 conversation keys. Region changes, disabling, session changes and consent
withdrawal prevent stale replies. In-flight HTTP is not forcibly canceled; answers are
discarded after control is reclaimed. No provider response or chat body is deliberately
logged by the delegate. Provider retention and other viewer chat logging are independent.

## Acceptance checks (run in a development grid)

- Starts in human mode; normal chat works unmodified with no AI environment configured.
- Toolbar selection, local mention, unrelated chat, object chat, muted avatars.
- Direct IM disclosure, AI OK, AI STOP, separate contexts, offline and group messages.
- Toggle off or start typing while waiting for response; no stale message is sent.
- Teleport before response, disconnect, change region, close direct IM tab.
- HTTP 401/429/timeout, malformed JSON, empty output, redirect and TLS failure.
- A response containing slash commands or newlines stays plain attributed chat.
- Other AI-tagged messages cannot trigger a response.
- A Second Life connection and RLVa cannot enable the delegate.

This is an experimental first implementation, not a compiled or live-tested release.
