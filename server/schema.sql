-- Stickman Decathlon leaderboard (Cloudflare D1 / SQLite)
-- No personal data: a random board id, an 8-character athlete tag, a country.

CREATE TABLE IF NOT EXISTS devices (
  id        TEXT PRIMARY KEY,          -- 32 hex chars, random, issued by /v1/register
  key       TEXT NOT NULL,             -- 64 hex chars, HMAC key shared with that board only
  created   INTEGER NOT NULL,
  last_sync INTEGER NOT NULL DEFAULT 0,
  last_t    INTEGER NOT NULL DEFAULT 0,  -- last signed timestamp (replay guard)
  banned    INTEGER NOT NULL DEFAULT 0
);

CREATE TABLE IF NOT EXISTS scores (
  device  TEXT NOT NULL,
  tag     TEXT NOT NULL,
  cc      TEXT NOT NULL,               -- ISO 3166 alpha-2, lowercase
  region  TEXT NOT NULL,
  ev      TEXT NOT NULL,               -- stable event key ("100m")
  rules   INTEGER NOT NULL,            -- event rules version
  perf    REAL NOT NULL,               -- seconds / metres / points
  sk      REAL NOT NULL,               -- sort key: lower is better (perf or -perf)
  fw      TEXT NOT NULL DEFAULT '',
  at      INTEGER NOT NULL,
  PRIMARY KEY (device, tag, ev, rules)
);
CREATE INDEX IF NOT EXISTS scores_board ON scores (ev, rules, sk);
CREATE INDEX IF NOT EXISTS scores_cc ON scores (ev, rules, cc, sk);
CREATE INDEX IF NOT EXISTS scores_region ON scores (ev, rules, region, sk);

-- registrations per (hashed IP, day): stops scripted mass sign-ups.
-- The IP itself is never stored; the hash is salted per day.
CREATE TABLE IF NOT EXISTS reglog (
  iph TEXT NOT NULL,
  day INTEGER NOT NULL,
  n   INTEGER NOT NULL,
  PRIMARY KEY (iph, day)
);

-- ghost racing: the run behind an athlete's best in a race (distance every 0.2 s)
CREATE TABLE IF NOT EXISTS ghosts (
  device TEXT NOT NULL,
  tag    TEXT NOT NULL,
  ev     TEXT NOT NULL,
  rules  INTEGER NOT NULL,
  perf   REAL NOT NULL,                -- finish time, s
  data   TEXT NOT NULL,                -- one char per sample: '0' + decimetres gained
  at     INTEGER NOT NULL,
  PRIMARY KEY (device, tag, ev, rules)
);

-- daily challenge: each athlete's best on the challenge of that UTC day
CREATE TABLE IF NOT EXISTS daily (
  day    INTEGER NOT NULL,             -- unix time / 86400
  device TEXT NOT NULL,
  tag    TEXT NOT NULL,
  cc     TEXT NOT NULL,
  ev     TEXT NOT NULL,
  rules  INTEGER NOT NULL,
  perf   REAL NOT NULL,
  sk     REAL NOT NULL,
  at     INTEGER NOT NULL,
  PRIMARY KEY (day, device, tag)
);
CREATE INDEX IF NOT EXISTS daily_board ON daily (day, sk);

-- athlete profiles for the website: trophy shelf (bits), gear worn, victory dance, daily streak
CREATE TABLE IF NOT EXISTS athletes (
  device   TEXT NOT NULL,
  tag      TEXT NOT NULL,
  cc       TEXT NOT NULL,
  trophies INTEGER NOT NULL,
  gear     INTEGER NOT NULL,
  dance    INTEGER NOT NULL,
  streak   INTEGER NOT NULL,
  at       INTEGER NOT NULL,
  PRIMARY KEY (device, tag)
);
