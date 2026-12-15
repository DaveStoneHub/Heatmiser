#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""
Week logger for the milestone 6 gate: a full week running without
intervention.

Listens to the bridge's console, timestamps every line into a log file and
follows the hourly HMBRIDGE-HEALTH line. At the end (or on Ctrl+C) it prints
a summary and a verdict. The gate fails on:

  - a reset of the board (HMBRIDGE-BOOT), or a firmware rollback,
  - a stall: no health line for 2.5 hours (board hung or console lost),
  - a stat clock left unset: once the bridge has run a day, its last
    confirmed clock write must never be more than 26 hours old,
  - the bridge losing the time (time=0 after it had it).

Stats offline, failed writes, Wi-Fi drops and Matter controllers are
reported for you to judge, and so are the HMBRIDGE-BADRX lines (one per
failed bus frame, from v0.6.1): per stat, by reason, with what the late
tails and timings say about the cause. HMBRIDGE-RXFIXED lines (replies
that lost their first byte and were put right) are counted per stat too.

If Windows drops the USB serial port (sleep, a USB power saving or a driver
reset), the logger notes it, waits for the port to come back and carries on.
If the port stays open but goes quiet for 65 minutes, it reopens it and asks
for a health line. A silence of 2.5 hours counts as a logger gap, not a
stall, only when the logger lost or reopened the port in it and the bridge's
up_s ran on with the clock; a restart still fails the gate.
Re-running with --log on an existing log picks the week up where it was.

    pip install pyserial
    python tools/week_logger.py --port COM5              # 7 days
    python tools/week_logger.py --port COM5 --hours 24   # a shorter run
    python tools/week_logger.py --port COM5 --log week-20261122-2213.log   # resume
    python tools/week_logger.py --parse week-20261123-0900.log
    python tools/week_logger.py --self-test
"""
import argparse
import datetime as dt
import re
import sys
import time

KV = re.compile(r'(\w+)=("[^"]*"|\S+)')
ANSI = re.compile(r'\x1b\[[0-9;]*m')
STALL_S = 2.5 * 3600
POKE_S = 65 * 60          # silent this long: reopen the port and ask for health
CLOCK_MAX_AGE_S = 26 * 3600


def kv(line):
    return {k: v.strip('"') for k, v in KV.findall(line)}


def num(d, k, default=0):
    try:
        return int(d.get(k, default))
    except ValueError:
        return default


class Tracker:
    def __init__(self):
        self.t0 = None
        self.t_last = None
        self.last_health_at = None
        self.first = None
        self.last = None
        self.health_lines = 0
        self.resets = []
        self.rollbacks = []
        self.stalls = 0
        self.clock_late = []
        self.time_lost = 0
        self.had_time = False
        self.offline_hours = {}
        self.max_drops = 0
        self.notices = 0
        self.blind = False        # the logger has lost the port
        self.blind_since = None
        self.gaps = []            # (start, seconds) the logger could not see
        self.last_up = None
        self.marker = False       # a LOGGER line since the last health line
        self.warned = False
        self.bad = {}             # addr -> BadStat, from HMBRIDGE-BADRX lines

    def feed(self, line, now):
        if self.t0 is None:
            self.t0 = now
            self.last_health_at = now
        self.t_last = now
        if line.startswith('LOGGER'):
            self.marker = True
            if line.startswith('LOGGER port lost'):
                self.blind = True
            elif line.startswith('LOGGER port back'):
                self.blind = False
            return 'GAP'
        if line.startswith('HMBRIDGE-BOOT'):
            self.resets.append((now, kv(line).get('reset_reason', '?')))
            return 'RESET'
        if line.startswith('HMBRIDGE-OTA') and ' rollback ' in f' {line} ':
            self.rollbacks.append(now)
            return 'ROLLBACK'
        if line.startswith('HMBRIDGE-BADRX'):
            d = kv(ANSI.sub('', line))
            a = num(d, 'addr')
            self.bad.setdefault(a, BadStat(a)).add(d)
            return 'BADRX'
        if line.startswith('HMBRIDGE-RXFIXED'):
            d = kv(ANSI.sub('', line))
            b = self.bad.setdefault(num(d, 'addr'), BadStat(num(d, 'addr')))
            b.fixed += 1
            b.name = d.get('name', b.name)
            b.model = d.get('model', b.model)
            return 'RXFIXED'
        if 'notice:' in line:
            self.notices += 1
            return 'NOTICE'
        if not line.startswith('HMBRIDGE-HEALTH'):
            return None
        h = kv(line)
        up = num(h, 'up_s')
        if self.health_lines and now - self.last_health_at > STALL_S:
            # A long silence. If the logger itself lost or reopened the port
            # in it, and the bridge's uptime ran on with the clock, the bridge
            # was fine and the logger was blind: a logger gap. Otherwise the
            # bridge stopped printing: a stall.
            gap = now - self.last_health_at
            ran_on = self.last_up is not None and abs((up - self.last_up) - gap) < 900
            if self.marker and ran_on:
                self.gaps.append((self.last_health_at, gap))
            else:
                self.stalls += 1
        self.marker = False
        self.warned = False
        self.health_lines += 1
        self.last_health_at = now
        if self.first is None:
            self.first = h
        self.last = h
        if self.last_up is not None and up < self.last_up:
            # Missed the boot line (the logger was not listening), but the
            # uptime went backwards: the board restarted.
            self.resets.append((now, 'seen from up_s'))
        self.last_up = up
        if num(h, 'time') == 1:
            self.had_time = True
        elif self.had_time:
            self.time_lost += 1
        age = num(h, 'clk_age_s', -1)
        if age < 0 and num(h, 'clk_ok') > 0:
            age = 0   # firmware v0.6.0 prints -1 in the second a clock write lands
        if up > 26 * 3600 and (age < 0 or age > CLOCK_MAX_AGE_S):
            self.clock_late.append((now, age))
        for a in h.get('offline', '-').split(','):
            if a and a != '-':
                self.offline_hours[a] = self.offline_hours.get(a, 0) + 1
        self.max_drops = max(self.max_drops, num(h, 'wifi_drops'))
        return 'HEALTH'

    def check_stall(self, now):
        """True once per silence, for a live warning. Whether a silence counts
        as a stall is decided when the next health line comes (or at the end)."""
        if self.blind or self.warned:
            return False
        if self.last_health_at and now - self.last_health_at > STALL_S:
            self.warned = True
            return True
        return False

    def finish(self, now):
        if self.health_lines and now - self.last_health_at > STALL_S:
            self.stalls += 1

    def ok(self):
        return not self.resets and not self.rollbacks and not self.stalls and not self.clock_late \
            and not self.time_lost and self.health_lines > 0

    def report(self, want_hours=None, now=None):
        self.finish(now if now is not None else (self.t_last or 0))
        print('\n==== Week summary ====')
        span = (self.t_last - self.t0) / 3600 if self.t0 is not None and self.t_last is not None else 0
        print(f'Logged {span:.1f} h, {self.health_lines} health lines')
        if self.last:
            l, f = self.last, self.first
            print(f"Firmware {l.get('fw')}, up {num(l, 'up_s') / 86400:.2f} days, "
                  f"{l.get('online')}/{l.get('zones')} stats online at the end")
            for k in ('polls', 'timeouts', 'crc', 'bad', 'wr_ok', 'wr_fail', 'clk_ok', 'clk_fail', 'clk_auto'):
                d = num(l, k) - num(f, k)
                print(f'  {k:9s} {num(l, k):9d}  (+{d} over the log)')
            print(f"  Wi-Fi drops {num(l, 'wifi_drops')}, Matter {'running' if num(l, 'matter') else 'not running'}"
                  f", {l.get('fabrics')} controller(s)")
        if self.offline_hours:
            print('Stats offline (health lines):', ', '.join(f'stat {a}: {n}' for a, n in
                                                          sorted(self.offline_hours.items(), key=lambda x: int(x[0]))))
        print(f'Notices: {self.notices}')
        if self.bad:
            lines = sum(b.total for b in self.bad.values())
            frames = sum(b.total - b.reasons.get('timeout', 0) for b in self.bad.values())
            print(f'Failed frames logged (HMBRIDGE-BADRX): {lines}, {frames} of them not timeouts')
            fixed = sum(b.fixed for b in self.bad.values())
            if fixed:
                print(f'Replies that lost their first byte and were put right (HMBRIDGE-RXFIXED): {fixed}')
            if self.last and self.first:
                grew = sum(num(self.last, k) - num(self.first, k) for k in ('crc', 'bad'))
                print(f'  crc + bad grew by {grew} over the log (fewer lines than that: some were '
                      'lost in logger gaps or came before the first health line)')
            for a in sorted(self.bad):
                for row in self.bad[a].report():
                    print('  ' + row)
        if self.gaps:
            print(f'Logger gaps (port lost, not counted as stalls): {len(self.gaps)}, '
                  f'{sum(g for _, g in self.gaps) / 3600:.1f} h in all')
        print(f'Resets: {len(self.resets)}', ''.join(f'\n  reset_reason={r}' for _, r in self.resets))
        print(f'Rollbacks: {len(self.rollbacks)}, stalls: {self.stalls}, '
              f'clock writes overdue: {len(self.clock_late)}, time lost: {self.time_lost}')
        ok = self.ok()
        if want_hours and span < want_hours - 0.5:
            print(f'Ran {span:.1f} h of the {want_hours} h asked for.')
            ok = False
        print('GATE:', 'PASS' if ok else 'FAIL')
        return 0 if ok else 1


class BadStat:
    """HMBRIDGE-BADRX lines for one stat."""
    def __init__(self, addr):
        self.addr = addr
        self.name = ''
        self.model = '?'
        self.total = 0
        self.reasons = {}
        self.ops = {}
        self.late = 0
        self.joined_ok = 0
        self.uart_err = 0
        self.cut_at = {}          # got= for short replies: where they stopped
        self.max_gap_us = 0
        self.diffs = []           # data bytes differing from the last good DCB
        self.retry_failed = 0     # failures on a retry (the first try failed too)
        self.fixed = 0            # HMBRIDGE-RXFIXED: lost first byte, put right

    def add(self, d):
        self.total += 1
        self.name = d.get('name', self.name)
        self.model = d.get('model', self.model)
        r = d.get('reason', '?')
        self.reasons[r] = self.reasons.get(r, 0) + 1
        op = d.get('op', '?')
        self.ops[op] = self.ops.get(op, 0) + 1
        if num(d, 'late'):
            self.late += 1
        if d.get('joined') == 'ok':
            self.joined_ok += 1
        self.uart_err += num(d, 'uart_err')
        if r == 'short':
            g = num(d, 'got')
            self.cut_at[g] = self.cut_at.get(g, 0) + 1
        gap = d.get('max_gap_us', '0').split('@')[0]
        self.max_gap_us = max(self.max_gap_us, int(gap) if gap.isdigit() else 0)
        if 'diff' in d:
            self.diffs.append(d['diff'])
        if d.get('try', '1/1').split('/')[0] != '1':
            self.retry_failed += 1

    def hints(self):
        """Plain reading of the pattern. Not proof, a pointer."""
        out = []
        n = self.total - self.reasons.get('timeout', 0)
        if not n:
            return out
        if self.joined_ok >= 0.8 * n:
            out.append('most replies were whole once the late tail is added: the stat paused '
                       'mid-reply and the bridge gave up early (timing or the model, not noise)')
        if self.uart_err:
            out.append(f'{self.uart_err} UART framing/parity errors: points at the wiring or termination')
        if self.cut_at:
            top, k = max(self.cut_at.items(), key=lambda x: x[1])
            if k >= 0.5 * sum(self.cut_at.values()) and sum(self.cut_at.values()) >= 3:
                out.append(f'short replies mostly stop at byte {top} ({k} times): a fixed place in the '
                           'frame suggests the stat, not random noise')
            elif len(self.cut_at) >= 3:
                out.append('short replies stop at scattered places: more like noise or a loose joint')
        return out

    def report(self):
        reasons = ', '.join(f'{r} {k}' for r, k in sorted(self.reasons.items(), key=lambda x: -x[1]))
        rows = [f'stat {self.addr} "{self.name}" {self.model}: {self.total} failed ({reasons or "none"}), '
                f'{self.fixed} put right',
                f'  late tail {self.late}, whole with it {self.joined_ok}, uart errors {self.uart_err}, '
                f'longest gap in a reply {self.max_gap_us / 1000:.1f} ms, failed on retry {self.retry_failed}']
        if self.cut_at:
            cuts = ', '.join(f'{g}x{k}' for g, k in sorted(self.cut_at.items(), key=lambda x: -x[1])[:6])
            rows.append(f'  short replies stopped at (bytes x times): {cuts}')
        rows += [f'  -> {h}' for h in self.hints()]
        return rows


def strip(raw):
    line = raw.split(' | ', 1)[1] if ' | ' in raw[:40] else raw
    line = re.sub(r'^(hm> )+', '', line.replace('\r', ' ').strip())
    # A bridge line can arrive behind the console prompt's escape codes or
    # another line's tail: start it at its own marker.
    i = line.find('HMBRIDGE-')
    return line[i:] if i > 0 else line


def read_log(path):
    """(time, line) for each logged line. Split on newlines only: a line can
    hold a bare carriage return from the console prompt, which Python would
    otherwise take as a line end and leave its tail without a time."""
    when = None
    with open(path, encoding='utf-8', errors='replace', newline='\n') as f:
        for raw in f:
            raw = raw.rstrip('\r\n')
            stamp = raw.split(' | ', 1)[0] if ' | ' in raw[:40] else None
            if stamp:
                try:
                    when = dt.datetime.fromisoformat(stamp).timestamp()
                except ValueError:
                    pass
            if when is not None:
                yield when, strip(raw)


def parse_file(path):
    t = Tracker()
    for now, line in read_log(path):
        t.check_stall(now)
        t.feed(line, now)
    return t.report()


def open_port(serial, args):
    ser = serial.Serial()
    ser.port = args.port
    ser.baudrate = args.baud
    ser.timeout = 1
    ser.dtr = False   # opening the port must not reset the board
    ser.rts = False
    ser.open()
    return ser


def run(args):
    try:
        import serial
    except ImportError:
        sys.exit('pyserial is missing: pip install pyserial')
    logname = args.log or dt.datetime.now().strftime('week-%Y%m%d-%H%M.log')
    t = Tracker()
    start = time.time()
    resumed = False
    try:
        for when, line in read_log(logname):
            if not resumed:
                start, resumed = when, True
            t.check_stall(when)
            t.feed(line, when)
    except FileNotFoundError:
        pass
    log = open(logname, 'a', encoding='utf-8')

    def note(line, when=None):
        when = time.time() if when is None else when
        stamp = dt.datetime.fromtimestamp(when).isoformat(timespec='milliseconds')
        log.write(f'{stamp} | {line}\n')
        log.flush()
        return t.feed(line, when), stamp

    end = start + args.hours * 3600
    if resumed:
        print(f'Resuming {logname}: started {dt.datetime.fromtimestamp(start):%a %d %b %H:%M}, '
              f'{t.health_lines} health lines so far, ends {dt.datetime.fromtimestamp(end):%a %d %b %H:%M}.')
        # Stamped where the log stopped, so a re-parse sees the gap too.
        note('LOGGER port lost (logger stopped)', t.t_last)
        note('LOGGER port back (logger resumed)')
    else:
        print(f'Logging to {logname} for {args.hours} h. Ctrl+C stops and prints the summary.')
    ser = None
    last_open_err = None
    last_poke = time.time()
    buf = b''
    try:
        while time.time() < end:
            if ser is None:
                try:
                    ser = open_port(serial, args)
                except (serial.SerialException, OSError) as e:
                    if str(e) != last_open_err:
                        last_open_err = str(e)
                        print(f'{dt.datetime.now():%m-%d %H:%M:%S} cannot open {args.port} ({e}); '
                              'retrying every 5 s. Is idf.py monitor or another logger still open?')
                    time.sleep(5)
                    continue
                last_open_err = None
                print(f'{dt.datetime.now():%m-%d %H:%M:%S} listening on {args.port}; asked the bridge for a health line')
                if t.blind:
                    _, stamp = note('LOGGER port back')
                    print(f'{stamp[5:19]} port {args.port} is back')
                time.sleep(1.0)
                ser.write(b'\r\n')      # clear a half-typed line first,
                time.sleep(0.5)          # or the console loses the 'h'
                ser.write(b'health\r\n')
                buf = b''
            try:
                chunk = ser.read(256)
            except (serial.SerialException, OSError) as e:
                _, stamp = note(f'LOGGER port lost ({e})')
                print(f'{stamp[5:19]} lost port {args.port} ({e}); waiting for it to come back')
                try:
                    ser.close()
                except Exception:
                    pass
                ser = None
                continue
            now = time.time()
            if chunk:
                buf += chunk
                while b'\n' in buf:
                    raw, buf = buf.split(b'\n', 1)
                    line = strip(raw.decode('utf-8', errors='replace').strip('\r'))
                    if not line:
                        continue
                    kind, stamp = note(line)
                    if kind in ('RESET', 'ROLLBACK', 'HEALTH'):
                        print(f'{stamp[5:19]} {line}')
                    if kind == 'RESET':
                        print('!! The board reset: the gate fails.')
            if ser is not None and t.last_health_at and now - max(t.last_health_at, last_poke) > POKE_S:
                # Windows can leave a port open but silent. Reopen it and ask.
                last_poke = now
                note(f'LOGGER port reopen (no health line for {POKE_S // 60} min)')
                print(f'{dt.datetime.now():%m-%d %H:%M:%S} no health line for {POKE_S // 60} min; reopening {args.port}')
                try:
                    ser.close()
                except Exception:
                    pass
                ser = None
                continue
            if t.check_stall(now):
                print('!! No health line for 2.5 hours: board hung or console lost.')
    except KeyboardInterrupt:
        pass
    finally:
        log.close()
        if ser is not None:
            ser.close()
    return t.report(args.hours, time.time())


def self_test():
    t = Tracker()
    t0 = 1_800_000_000
    good = ('HMBRIDGE-HEALTH up_s={up} fw=v0.6.0 zones=12 online=11 offline=9 polls={p} timeouts=3 crc=0 bad=0 '
            'wr_ok=4 wr_fail=0 clk_ok={c} clk_fail=0 clk_auto={c} clk_age_s={age} time=1 wifi=1 wifi_drops=0 '
            'matter=1 fabrics=2 ota="idle" trial=0')
    for h in range(0, 169):
        t.check_stall(t0 + h * 3600)
        t.feed(good.format(up=h * 3600, p=h * 4000, c=h // 24, age=(h % 24) * 3600 + 60), t0 + h * 3600)
    assert t.ok(), 'a clean week passes'
    assert t.offline_hours == {'9': 169}
    t.feed('HMBRIDGE-BOOT reset_reason=4', t0 + 169 * 3600)
    assert not t.ok(), 'a reset fails'
    t = Tracker()
    t.feed(good.format(up=30 * 3600, p=0, c=1, age=27 * 3600), t0)
    assert not t.ok(), 'a clock write older than 26 h fails'
    t = Tracker()
    t.feed(good.format(up=3600, p=0, c=0, age=-1), t0)
    t.finish(t0 + 3 * 3600)
    assert not t.ok(), 'no health line for 3 h is a stall'
    assert kv('HMBRIDGE-OTA rollback version=v0.6.1') == {'version': 'v0.6.1'}
    t = Tracker()
    t.feed(good.format(up=3600, p=0, c=0, age=60), t0)
    t.feed('HMBRIDGE-OTA rollback version=v0.6.1', t0 + 10)
    assert not t.ok(), 'a rollback fails'
    t = Tracker()
    t.feed(good.format(up=3600, p=0, c=0, age=60), t0)
    t.feed('LOGGER port lost (GetOverlappedResult failed)', t0 + 600)
    t.check_stall(t0 + 6 * 3600)
    t.feed('LOGGER port back', t0 + 6 * 3600)
    t.feed(good.format(up=3600 + 6 * 3600, p=0, c=0, age=60), t0 + 6 * 3600 + 5)
    assert t.ok() and len(t.gaps) == 1, 'a lost port is a logger gap, not a stall'
    t = Tracker()
    t.feed(good.format(up=3600, p=0, c=0, age=60), t0)
    t.feed(good.format(up=3600 + 4 * 3600, p=0, c=0, age=60), t0 + 4 * 3600)
    assert not t.ok(), 'silence with no logger event is a stall'
    t = Tracker()
    t.feed(good.format(up=3600, p=0, c=0, age=60), t0)
    t.feed('LOGGER port lost (access denied)', t0 + 3.6 * 3600)
    t.feed('LOGGER port back', t0 + 3.6 * 3600 + 5)
    t.feed(good.format(up=3600 + 4 * 3600, p=0, c=0, age=60), t0 + 4 * 3600)
    assert t.ok() and len(t.gaps) == 1, 'a port that went silent then errored is a logger gap'
    t = Tracker()
    t.feed(good.format(up=3600, p=0, c=0, age=60), t0)
    t.feed('LOGGER port lost (x)', t0 + 600)
    t.feed(good.format(up=100, p=0, c=0, age=60), t0 + 4 * 3600)
    assert not t.ok(), 'a gap that hides a restart still fails'
    t.feed(good.format(up=200, p=0, c=0, age=60), t0 + 7 * 3600)
    assert not t.ok(), 'uptime going backwards is a reset'
    t = Tracker()
    t.feed(good.format(up=30 * 3600, p=0, c=12, age=-1), t0)
    assert t.ok(), 'clk_age_s=-1 right after a write is not overdue'
    assert strip('\x1b[0Khm> HMBRIDGE-HEALTH up_s=1').startswith('HMBRIDGE-HEALTH')
    assert strip('2026-11-24T08:10:10.000 | I (1) x: y HMBRIDGE-HEALTH up_s=1') == 'HMBRIDGE-HEALTH up_s=1'
    t = Tracker()
    t.feed(good.format(up=3600, p=0, c=0, age=60), t0)
    for i in range(4):
        t.feed('HMBRIDGE-BADRX addr=4 name="Kitchen" model=PRT/HW op=poll try=1/2 reason=short got=213 '
               'want=304 late=91 joined=ok max_gap_us=400@208 uart_err=0 rx[213]=81.30\x1b[0m', t0 + i)
    t.feed('HMBRIDGE-BADRX addr=7 name="Lounge" model=PRT op=poll try=2/2 reason=timeout got=0', t0 + 9)
    assert t.bad[4].total == 4 and t.bad[4].joined_ok == 4 and t.bad[4].cut_at == {213: 4}
    assert t.bad[4].name == 'Kitchen' and t.bad[7].retry_failed == 1
    assert any('paused' in h for h in t.bad[4].hints())
    assert strip('\x1b[0;33mW (12) hm_poll: HMBRIDGE-BADRX addr=4').startswith('HMBRIDGE-BADRX')
    t.feed('HMBRIDGE-RXFIXED addr=3 name="Kitchen" model=PRT/HW len=108 turn_us=9124 uart_err=0 t_ms=1\x1b[0m',
           t0 + 20)
    assert t.bad[3].fixed == 1 and t.bad[3].total == 0 and t.bad[3].name == 'Kitchen'
    assert t.bad[3].report()[0].startswith('stat 3 "Kitchen" PRT/HW: 0 failed (none), 1 put right')
    print('self-test passed')
    return 0


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('--port', help='serial port, e.g. COM5 or /dev/ttyACM0')
    p.add_argument('--baud', type=int, default=115200)
    p.add_argument('--hours', type=float, default=168)
    p.add_argument('--log', help='log file name (default week-YYYYMMDD-HHMM.log)')
    p.add_argument('--parse', metavar='LOG', help='analyse a saved log instead of running')
    p.add_argument('--self-test', action='store_true')
    args = p.parse_args()
    if args.self_test:
        sys.exit(self_test())
    if args.parse:
        sys.exit(parse_file(args.parse))
    if not args.port:
        p.error('--port is required unless --parse or --self-test is given')
    sys.exit(run(args))


if __name__ == '__main__':
    main()
