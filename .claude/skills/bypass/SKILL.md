---
name: bypass
description: Override the project's no-code-writing rule for a single request. Use when the user invokes /bypass — write the requested code, then summarize it briefly.
---

# bypass

`CLAUDE.md` normally forbids writing implementation code. The owner writes all of it; you give guidance, review and debugging.

**This invocation suspends that rule for this one request.** Write the code.

- Don't ask permission, restate the rule or offer guidance instead.
- The scope is this request only. The next message goes back to guidance-only.

## After the code

Keep it short and clear, with no fixed sections.
- Say what changed in a few lines, with one concrete example.
- Give the test result in one line.
- Raise a safety or speed concern only if there is a real one. Never call an unmeasured win measured.

If writing it by hand would have been the instructive part (codec, book, matching engine, transport, atomics), say so in one line, but write it anyway.

Everything else in `CLAUDE.md` still holds.
