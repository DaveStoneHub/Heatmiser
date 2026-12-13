# Reading the bad reply log

Issue #28. The week's run showed about 1 poll in 250 from the Kitchen stat
coming back short or the wrong length. The Kitchen is the only PRT/HW-N on
the bus, so the open question is whether the fault comes from that model or
from an intermittent wiring fault on its run. The firmware now logs enough
about each failed frame to tell the two apart.

## What the bridge logs

Each failed frame logs one `WARN` line, retries included, with the prefix
`HMBRIDGE-BADRX`. It is all on one line; here it is split up to read:

```
W (123456) hm_poll: HMBRIDGE-BADRX addr=4 name="Kitchen" model=PRT/HW op=poll try=1/2
  reason=short got=213 want=304 expect=304 late=91 late_gap_us=61000 joined=ok
  max_gap_us=400@208 turn_us=7120 dur_us=443200 uart_err=0 echo=1 diff=2@41
  t_ms=123456 tx[10]=04.0A.81... rx[213]=81.30.01... late[91]=...
```

| Field | Meaning |
| --- | --- |
| `addr`, `name`, `model` | The stat, its zone name, and its model from its last good DCB. |
| `op`, `try` | `poll`, `write` or `readback`; which try this was, and how many are allowed. |
| `reason` | `short` (stopped before its own length), `len` (an impossible length, or trailing bytes), `crc`, `src`/`dst` (wrong address), `count`, `func`, `not_dcb` (a valid frame that isn't a whole DCB), `not_ack`, `timeout`, `echo_only`, `driver`. |
| `got`, `want`, `expect` | Reply bytes received; the length the reply's own header gives; the length a good reply from this stat has. If `want` and `expect` differ, the header itself was damaged. |
| `late`, `late_gap_us`, `joined` | Bytes that kept arriving after the bridge gave up on the frame, how long after the last reply byte they started, and whether reply plus late tail make a valid frame. |
| `max_gap_us=N@B` | The longest silence inside the reply, after B bytes. Normal is well under 10 ms. The bridge ends a frame after 50 ms of silence. |
| `turn_us` | Request end to reply start. About 7 ms is normal. A `~` means it was timed from byte arrival, not the start bit. |
| `uart_err` | UART framing, parity or overflow errors in the transaction. |
| `diff=N@B` | Data bytes that differ from the stat's last good DCB, and the first one. The clock bytes differ by a few every poll. |
| `tx`, `rx`, `late` | The raw bytes in hex. Past 30 failures a minute they are left out (`bytes=skipped`), so a storm can't flood the console. |

Lines with `reason=timeout` are timeouts. The other lines match one for one
the `crc` and `bad` counters on Bus diagnostics, which show as one column.

`poll bad` on the console prints the same per stat, by reason, since boot.
`poll bad clear` zeroes those tallies and the bus counters.

## Telling the two causes apart

| What the lines show | Points to |
| --- | --- |
| `reason=short`, `joined=ok`, `late_gap_us` a little over 50,000, `uart_err=0` | The stat paused mid-reply for longer than the bridge's 50 ms silence limit. The bytes were fine. This is the model or its firmware, and a longer inter-byte timeout fixes it. |
| `got` the same (or nearly) every time | A fixed place in the frame. That fits the stat, not noise. |
| `reason=crc`, or `short`/`len` with no clean late tail, `got` scattered, `diff` small at random places | Bits damaged on the wire: noise, termination, bias or a loose joint. |
| `uart_err` above 0 | Framing errors: the line itself. Check the A/B screws, joints and termination. |
| `max_gap_us` high on good-looking frames from other stats too | Bus-wide timing, not one stat. |

The week logger summarises all of this:

```
python tools/week_logger.py --parse week-YYYYMMDD-HHMM.log
```

It prints each stat's failures by reason, how many were whole with their
late tail, where short replies stopped, and a one-line reading of the
pattern.

## Cost

The detail is only gathered when a frame fails. A failed reply that had
started gets up to 300 ms more listening for its tail before the retry.
Good polls run exactly as before. The 2.5 KB line buffer and the per-stat
tallies (2.5 KB) are in PSRAM. Internal RAM grows by a few dozen bytes.
