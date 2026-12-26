"""Persistent TCP receiver for Gateway IoT. Python 3.9+."""
import argparse
import csv
import datetime as dt
import ipaddress
import math
import os
from pathlib import Path
import socketserver
import threading
import time

ROOT = Path(__file__).resolve().parent
HEADER = ['gateway_id','node_id','seq','uptime_ms','temp_c','humidity','timestamp']
LEGACY = HEADER[1:-1]
def parse_row(fields):
    if len(fields) == 5:
        fields = [*fields, 'NA']
    if len(fields) != 6:
        raise ValueError('Bad field count')
    node, seq, uptime = map(int, fields[:3])
    t, h = map(float, fields[3:5])
    stamp = fields[5]
    if not (1 <= node <= 247 and 1 <= seq <= 0xffffffff and 0 <= uptime <= 0xffffffff and math.isfinite(t) and 0 <= h <= 100):
        raise ValueError('Bad data')
    if t != round(t,2) or h != round(h,2): raise ValueError('Unsupported precision')
    if stamp != 'NA':
        parsed = dt.datetime.fromisoformat(stamp)
        if len(stamp) != 25 or parsed.utcoffset() != dt.timedelta(hours=7):
            raise ValueError('Bad timestamp')
    return (str(node), str(seq), str(uptime), format(t,'.2f'), format(h,'.2f'), stamp)

class Store:
    def __init__(self, root):
        self.root = root
        self.lock = threading.RLock()
        self.records = {}
        self.io_failed = False
        self.status = {}
        self.live = {}
        self.events = {}
        self.last_seen = 0
        self.path = root/'receiver_v2.csv'
        for name, header in [('receiver_test.csv', LEGACY), ('receiver_v2.csv', HEADER)]:
            path = root/name
            if not path.exists() or path.stat().st_size == 0: continue
            with path.open(newline='',encoding='utf-8-sig') as f:
                reader = csv.reader(f, strict=True)
                if next(reader) != header: raise ValueError(f'{name}: invalid header')
                for row in reader:
                    if not row: continue
                    if name == 'receiver_v2.csv':
                        if row[0] != 'GW001': raise ValueError('Unknown gateway')
                        row = row[1:]
                    self.register(parse_row(row), False)
        if not self.path.exists() or self.path.stat().st_size == 0:
            self.append(HEADER)
    def append(self, row):
        with self.path.open('a',newline='',encoding='utf-8') as f:
            csv.writer(f).writerow(row)
            f.flush()
            os.fsync(f.fileno())
    def register(self, row, persist=True):
        seq = int(row[1])
        with self.lock:
            if self.io_failed: raise OSError("CSV unavailable")
            if seq in self.records:
                if self.records[seq] != row: raise ValueError('SEQ conflict')
                return
            if persist:
                try: self.append(('GW001', *row))
                except OSError:
                    self.io_failed = True
                    raise
            self.records[seq] = row
    def register_batch(self, rows):
        if not 1 <= len(rows) <= 8:
            raise ValueError('Bad batch size')
        seqs = [int(r[1]) for r in rows]
        if any(b <= a for a, b in zip(seqs, seqs[1:])):
            raise ValueError('Batch SEQ not increasing')
        with self.lock:
            if self.io_failed: raise OSError("CSV unavailable")
            new = []
            for seq, row in zip(seqs, rows):
                if seq in self.records:
                    if self.records[seq] != row:
                        raise ValueError('SEQ conflict')
                else:
                    new.append((seq, row))
            # Validate all rows before appending; ACK only after flush + fsync.
            if new:
                try:
                    with self.path.open('a', newline='', encoding='utf-8') as f:
                        csv.writer(f).writerows(('GW001', *row) for _, row in new)
                        f.flush()
                        os.fsync(f.fileno())
                except OSError:
                    # Do not ACK additional traffic until restart/reconcile.
                    self.io_failed = True
                    raise
                self.records.update(new)
        return seqs[-1], len(new)
    def process(self, msg):
        if self.io_failed: raise OSError('CSV write error - inspect log and restart')
        if msg == 'PING': return 'PONG'
        p = msg.split(',')
        if msg.startswith('BATCH,GW001,'):
            rows = [parse_row(raw.split(',')) for raw in msg[len('BATCH,GW001,'):].split('|')]
            last, new = self.register_batch(rows)
            print(f'[BATCH] COUNT={len(rows)} | NEW={new} | LAST_SEQ={last} | ACKB', flush=True)
            return f'ACKB,GW001,{last},{len(rows)}'
        if p[0] == 'LIVE' and p[1:2] == ['GW001']:
            row = parse_row(p[2:])
            node, seq = int(row[0]), int(row[1])
            with self.lock:
                old = self.live.get(node)
                if seq in self.records and self.records[seq] != row:
                    raise ValueError('LIVE SEQ conflict')
                if old is None or seq > int(old[1]):
                    self.live[node] = row
                    print(f'[LIVE] NODE={node} SEQ={seq} | TEMP={row[3]} C | HUM={row[4]} %RH | RTC={row[5]}', flush=True)
                elif seq == int(old[1]) and row != old:
                    raise ValueError('LIVE SEQ conflict')
            # LIVE is display only, not a durable checkpoint.
            return f'LIVE_ACK,GW001,{seq}'
        if p[0] == 'EVENT' and len(p) == 6 and p[1] == 'GW001':
            event_id, kind = p[2:4]
            up, mv = map(int,p[4:])
            parts = event_id.split('-')
            if (len(parts)!=2 or not 1<=len(parts[0])<=8 or
                any(c not in '0123456789abcdef' for c in parts[0]) or
                not parts[1].isdigit() or kind not in ('POWER_WARNING','POWER_RECOVERED')
                or not 0 <= up <= 0xffffffff or not 0 <= mv <= 5000):
                raise ValueError('Bad event')
            with self.lock:
                old=self.events.get(event_id)
                event=(kind,up,mv)
                if old is not None and old!=event: raise ValueError('Event ID conflict')
                if old is None:
                    self.events[event_id]=event
                    if len(self.events)>1024: self.events.pop(next(iter(self.events)))
                    print(f'[EVENT] {kind} | UPTIME={up} ms | ADC={mv} mV',flush=True)
            return f'EVENT_ACK,GW001,{event_id}'
        if p[0] == 'DATA' and p[1:2] == ['GW001']:
            row = parse_row(p[2:])
            self.register(row)
            print(f'[DATA] NODE={row[0]} SEQ={row[1]} | TEMP={row[3]} C | HUM={row[4]} %RH | RTC={row[5]} | ACK',flush=True)
            return 'ACK,GW001,'+row[1]
        if p[0] == 'STATUS' and len(p) == 15 and p[1] == 'GW001':
            if p[2] not in ('ETH','WIFI') or p[3] not in ('-1','0','1'):
                raise ValueError('Invalid mode')
            status = dict(mode=p[2], switching=int(p[3]), version=p[4],
                          last_seq=int(p[5]), last_ack=int(p[6]), pending=int(p[7]),
                          sd=p[8]=='1', power_mv=int(p[9]), power=p[10],
                          ota_ready=p[11]=='1', rtc=p[12],
                          ip=str(ipaddress.IPv4Address(p[13])), action=p[14])
            with self.lock:
                self.status = status
                self.last_seen = time.monotonic()
                print(f"[STATUS] MODE={status['mode']} | LAST_SEQ={status['last_seq']} | LAST_ACK={status['last_ack']} | PENDING={status['pending']} | POWER={status['power_mv']}mV {status['power']}",flush=True)
            return 'OK'
        raise ValueError('Unsupported record')

class TCP(socketserver.ThreadingTCPServer):
    allow_reuse_address=True
    daemon_threads=True
class Handler(socketserver.StreamRequestHandler):
    def handle(self):
        print(f'[CONNECT] {self.client_address}',flush=True)
        self.request.settimeout(15)
        try:
            while True:
                raw=self.rfile.readline(4096)
                if not raw: return
                if not raw.endswith(b'\n'): return
                if raw==b'GET_FIRMWARE\n' and hasattr(self,'send_image'):
                    self.send_image()
                    return
                try:
                    if raw.startswith((b'BIN,',b'PART,')) and hasattr(self,'receive_binary'):
                        reply=self.receive_binary(raw)
                    else:reply=self.server.store.process(raw.decode('ascii').strip())
                except (ValueError, OSError) as exc:
                    print('[REJECT]',exc,flush=True); return
                if reply is None:continue
                self.wfile.write((reply+'\n').encode('ascii'))
        except (OSError, UnicodeError): return

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--host',action='append',type=ipaddress.IPv4Address)
    p.add_argument('--wifi-host',type=ipaddress.IPv4Address)
    p.add_argument('--data-dir',type=Path,default=ROOT)
    args=p.parse_args()
    hosts=list(dict.fromkeys([str(x) for x in (args.host or ['192.168.10.10'])]+([str(args.wifi_host)] if args.wifi_host else [])))
    if '0.0.0.0' in hosts: p.error('Use explicit interface IPs')
    args.data_dir.mkdir(parents=True,exist_ok=True)
    store=Store(args.data_dir)
    servers=[]
    try:
        for host in hosts:
            s=TCP((host,5000), Handler); s.store=store; servers.append(s)
        for s in servers:
            threading.Thread(target=s.serve_forever,daemon=True).start()
            print('[LISTEN]',s.server_address,flush=True)
        print(f'[CSV] {store.path}',flush=True)
        print('[SERVER] Waiting for Gateway...',flush=True)
        while True: time.sleep(1)
    except KeyboardInterrupt: pass
    finally:
        for s in servers:
            s.server_close()
        print('[SERVER] STOPPED',flush=True)
if __name__=='__main__': main()
