# OpenBot /api/v2 wire transcript (checkpoint 1.A, 2026-11-29)

Captured from the Mac with `curl`-equivalent requests to `https://api.open.bot`, org `01a2052d-f330-75bf-91fc-20a43b59360b`, Bot `agent_ec5a86d7-d2de-4948-a02c-0d17c26ba234`. Headers sent: `Authorization: Bearer obk_…` (redacted), `Accept-Encoding: identity`, `Content-Type: application/json` on writes, no `Origin`. Person ids are masked.

## Findings

- **Every write needs `Idempotency-Key`**, including `createConversation` (400 `VALIDATION_ERROR` without it).
- **`createConversation` is not find-or-create**: a second call with the same Bot and a new key returned a different conversation (`store.create` → `makeChannel`, `channels/routes.ts:858`). Look up the existing chat with `listConversations?botId=` instead.
- **Send replay** with the same key and body returns the original 202 plus `idempotent-replayed: true`; the same message `id` with a new key returns `202 {"queued":false}`.
- **The 202 `id` is the run id.** `getConversationRun` returns 404 `CONVERSATION_RUN_NOT_FOUND` while the run is queued, then 200 with `outcome` once it has run.
- **Every response has `Content-Length` and `Connection: close`**: no chunking, no gzip, and no connection reuse, so each request is a fresh TLS handshake.
- `listConversationMessages` (newest first) shows the Bot reply directly above the person's own message id; one-Bot conversations report `status: completed` and `createdAt: null`.

## Requests

### createConversation — POST /conversations → 201 (381 ms, 238 B)

Idempotency-Key: `puck-smoke-create-1795985446`  
Request body: `{"botIds": ["agent_ec5a86d7-d2de-4948-a02c-0d17c26ba234"]}`  
Response headers: `{"content-type": "application/json", "content-length": "238", "connection": "close"}`

```json
{
 "conversation": {
  "id": "channel_5f0e255e-343b-4dc4-9f9e-df0706c6ce63",
  "name": "General Assistant",
  "botIds": [
   "agent_ec5a86d7-d2de-4948-a02c-0d17c26ba234"
  ],
  "threadId": "55569917-dab5-87cf-ab13-b305e88f0259",
  "active": true,
  "lastMessageAt": null
 }
}
```

### createConversation (again, new key) — POST /conversations → 201 (532 ms, 238 B)

Idempotency-Key: `puck-smoke-create-1795985446-2`  
Request body: `{"botIds": ["agent_ec5a86d7-d2de-4948-a02c-0d17c26ba234"]}`  
Response headers: `{"content-type": "application/json", "content-length": "238", "connection": "close"}`

```json
{
 "conversation": {
  "id": "channel_dd4de9b7-fc0c-4e3d-bf71-aa3bfd04cad7",
  "name": "General Assistant",
  "botIds": [
   "agent_ec5a86d7-d2de-4948-a02c-0d17c26ba234"
  ],
  "threadId": "55569917-dab5-868a-957a-0df89b113c5b",
  "active": true,
  "lastMessageAt": null
 }
}
```

### send — POST /conversations/channel_5f0e255e-343b-4dc4-9f9e-df0706c6ce63/messages → 202 (618 ms, 59 B)

Idempotency-Key: `puck-smoke-1795985447-k1`  
Request body: `{"id": "puck-smoke-1795985447", "text": "Reply with just the word ok. (puck wire smoke test)", "botId": "agent_ec5a86d7-d2de-4948-a02c-0d17c26ba234"}`  
Response headers: `{"content-type": "application/json", "content-length": "59", "connection": "close"}`

```json
{
 "id": "6a256387-f0b7-4080-b7ad-aa30c7f20fd4",
 "queued": true
}
```

### send replay (same key+body) — POST /conversations/channel_5f0e255e-343b-4dc4-9f9e-df0706c6ce63/messages → 202 (196 ms, 59 B)

Idempotency-Key: `puck-smoke-1795985447-k1`  
Request body: `{"id": "puck-smoke-1795985447", "text": "Reply with just the word ok. (puck wire smoke test)", "botId": "agent_ec5a86d7-d2de-4948-a02c-0d17c26ba234"}`  
Response headers: `{"content-type": "application/json", "content-length": "59", "idempotent-replayed": "true", "connection": "close"}`

```json
{
 "id": "6a256387-f0b7-4080-b7ad-aa30c7f20fd4",
 "queued": true
}
```

### send same id, new key — POST /conversations/channel_5f0e255e-343b-4dc4-9f9e-df0706c6ce63/messages → 202 (507 ms, 16 B)

Idempotency-Key: `puck-smoke-1795985447-k2`  
Request body: `{"id": "puck-smoke-1795985447", "text": "Reply with just the word ok. (puck wire smoke test)", "botId": "agent_ec5a86d7-d2de-4948-a02c-0d17c26ba234"}`  
Response headers: `{"content-type": "application/json", "content-length": "16", "connection": "close"}`

```json
{
 "queued": false
}
```

### send without Idempotency-Key — POST /conversations/channel_5f0e255e-343b-4dc4-9f9e-df0706c6ce63/messages → 400 (164 ms, 395 B)

Request body: `{"id": "puck-smoke-1795985447-noidem", "text": "Reply with just the word ok. (puck wire smoke test)", "botId": "agent_ec5a86d7-d2de-4948-a02c-0d17c26ba234"}`  
Response headers: `{"content-type": "application/problem+json", "content-length": "395", "connection": "close"}`

```json
{
 "type": "https://open.bot/errors/validation-error",
 "title": "Request validation failed.",
 "status": 400,
 "detail": "Every write needs an Idempotency-Key header: a value you make once for this write and send again only to retry it.",
 "code": "VALIDATION_ERROR",
 "category": "validation",
 "retryable": false,
 "requestId": "req_f8ac3026-e2fe-4c56-b499-73c893b0b766",
 "traceId": "64a9298a53d447c0612977561436fef8"
}
```

### getConversationRun #0 — GET /conversations/channel_5f0e255e-343b-4dc4-9f9e-df0706c6ce63/runs/6a256387-f0b7-4080-b7ad-aa30c7f20fd4 → 404 (205 ms, 332 B)

Response headers: `{"content-type": "application/problem+json", "content-length": "332", "connection": "close"}`

```json
{
 "type": "https://open.bot/errors/conversation-run-not-found",
 "title": "Run not found.",
 "status": 404,
 "detail": "Couldn't find that run in this conversation.",
 "code": "CONVERSATION_RUN_NOT_FOUND",
 "category": "not_found",
 "retryable": false,
 "requestId": "req_f0ca79c2-cf00-45d7-b299-3e9dd8256b1c",
 "traceId": "0b199e02ea04760167301cb90ef4c8d4"
}
```

### getConversationRun #1 — GET /conversations/channel_5f0e255e-343b-4dc4-9f9e-df0706c6ce63/runs/6a256387-f0b7-4080-b7ad-aa30c7f20fd4 → 200 (287 ms, 112 B)

Response headers: `{"content-type": "application/json", "content-length": "112", "connection": "close"}`

```json
{
 "run": {
  "id": "6a256387-f0b7-4080-b7ad-aa30c7f20fd4",
  "outcome": "succeeded",
  "endedAt": "2026-11-29T20:50:50.995Z"
 }
}
```

### listConversationMessages — GET /conversations/channel_5f0e255e-343b-4dc4-9f9e-df0706c6ce63/messages?limit=3&botId=agent_ec5a86d7-d2de-4948-a02c-0d17c26ba234 → 200 (299 ms, 433 B)

Response headers: `{"content-type": "application/json", "content-length": "433", "connection": "close"}`

```json
{
 "messages": [
  {
   "id": "msg_06e463054455f8ca016b0c902ab6c087d18395f956569c5aa3",
   "role": "bot",
   "personId": null,
   "botId": "agent_ec5a86d7-d2de-4948-a02c-0d17c26ba234",
   "text": "ok",
   "status": "completed",
   "createdAt": null
  },
  {
   "id": "puck-smoke-1795985447",
   "role": "person",
   "personId": "<masked>",
   "botId": null,
   "text": "Reply with just the word ok. (puck wire smoke test)",
   "status": "completed",
   "createdAt": null
  }
 ],
 "nextCursor": null
}
```
