# Backlog

## Features (parked)

- AI voice view via Open WebUI (`:3000`) — OK long-press reserved as its trigger (`AppEvent::AiVoiceRequest`). Voice **in** only (PDM mic GPIO19/20; no speaker — buzzer beeps as feedback), text response on e-ink. Recording UX: press-and-hold-to-talk — hold the AI/power button for the duration of the recording, show a big microphone symbol on screen while held, release to stop and send. Not in the Up/Down page cycle; the view only appears when an actual response arrives. Planned extension: LLM-directed UI actions via a bounded action vocabulary in the response contract (function-calling or JSON): jump to page, meal-plan day, open a Homebox container with an item highlight — maps onto the existing page state machine and row bands; auto-execute, malformed actions degrade to plain text
- Final visual pass over all pages