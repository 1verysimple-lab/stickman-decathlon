# Leaderboard server (Cloudflare Worker + D1)

Free tier is plenty: one Worker, one D1 (SQLite) database, no other services.

## Deploy (once, about 5 minutes)

```sh
cd server
npx wrangler login                                  # opens the browser, sign in / create a free Cloudflare account
npx wrangler d1 create stickman-decathlon           # prints a database_id
#   -> paste it into wrangler.toml (database_id = "...")
npx wrangler d1 execute stickman-decathlon --remote --file schema.sql
npx wrangler secret put SALT                        # any random text (salts the per-IP rate-limit hash)
npx wrangler deploy                                 # prints https://stickman-decathlon-api.<you>.workers.dev
```

Then point the game and the website at it:

1. `server/api_url.txt`: put the URL on one line (no trailing slash), rebuild and flash.
2. `docs/config.js`: set `api: "https://stickman-decathlon-api.<you>.workers.dev"` and push.

## Test

```sh
npx wrangler d1 execute stickman-decathlon --local --file schema.sql
npx wrangler dev --local          # in one terminal
python test_client.py             # in another: plays a full board conversation
python test_client.py https://stickman-decathlon-api.<you>.workers.dev   # against the live server
```

## Protocol

| Endpoint | Body | Reply |
|---|---|---|
| `GET /v1/time` | - | `T <unix>` |
| `POST /v1/register` | `T <t>` `P <nonce>` with `SHA256("SDREG\|t\|nonce")` starting with 18 zero bits | `ID <32 hex>` `KEY <64 hex>` |
| `POST /v1/sync` | headers `X-Dev`, `X-Sig` = hex HMAC-SHA256(key, body); lines `T`, `FW`, `C <cc>...`, `S <ev> <rules> <tag> <cc> <perf>` | `OK n`, then per event `E ev rules`, `W perf tag cc` (top 3), `N cc perf tag`, `R cc perf tag holder_cc` |
| `GET /v1/board` | - | JSON for the website, cached 60 s |

Boards use plain text (tiny, and the firmware has no JSON parser). Spaces in tags travel as `_`.

## Anti-spam

The firmware is public, so any secret in it could be extracted. Instead:

- **Registration:** proof of work, plus a limit of 5 new boards per IP per day. The IP is only kept as a salted daily hash.
- **Signed syncs:** each board signs with its own key, so a bad board can be banned: `UPDATE devices SET banned = 1 WHERE id = '...'`.
- **Replay protection:** a timestamp window of ±10 minutes, and timestamps must keep increasing.
- **Rate limit:** one sync per 30 seconds per board.
- **Sanity checks:** a min/max bound per event (in `EVENTS` in `src/worker.js`), a tag charset rule, and a profanity filter.

**Retuning an event:** bump its `.rules` in the firmware. Its board then starts fresh, so old and new results never mix.

Stored data: random board id, athlete tag (8 chars), country code, event, result, firmware version, timestamps. Nothing else.
