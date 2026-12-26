"""Laptop monitor for the supplied RS485_master 1.1.0 and Ethernet extension 1.2.0-LAN."""
import csv, io, json, os, re, shutil, sqlite3, subprocess, sys, tempfile, threading, time, webbrowser
from datetime import date,timedelta,datetime
from pathlib import Path
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import urlsplit,parse_qs
import receiver,socket
from collections import deque
import secrets
import ipaddress

FILES=['gateway_v2.csv','gateway_test.csv','ack_v2.txt','ack_test.txt','analog.csv']
live_rows={1:deque(maxlen=120),2:deque(maxlen=120)}
seen={}
live_history=deque(maxlen=200)



ROOT=Path(__file__).resolve().parent
HOME=ROOT/'data'
PORT=8791
HOST='192.168.10.10'
WIFI_HOST='192.168.40.100'
WIFI_NETWORK=ipaddress.IPv4Network(WIFI_HOST+'/24',strict=False)
BOARD='192.168.10.20'
LOCK=threading.RLock()
clock=time.time
state=dict(listener='ready',contact=0,peer='',error='',demo=False,eth=False)
SQL={
 'analog':"select rtc,datetime(received,'unixepoch','localtime') as laptop_time,seq,uptime,ain0_mv,ain1_mv,adc0_mv,adc1_mv,power_mv,rail_mv,level,log from analog",
 'samples':"select datetime(received,'unixepoch','localtime') as laptop_time,node,seq,uptime,temp_c,rh,rtc from samples",
 'status':"select datetime(received,'unixepoch','localtime') as laptop_time,mode,power_mv,power,ain0_mv,ain1_mv,adc0_mv,adc1_mv,seq,ack,pending,sd,source,radio,wifi_ip from status",
 'events':"select datetime(received,'unixepoch','localtime') as laptop_time,event_id,kind,uptime,mv from events"}
def check(ok):
    if not ok:raise ValueError('Invalid field')

def setup():
    global db
    HOME.mkdir(exist_ok=True)
    db=sqlite3.connect(HOME/'gateway.sqlite3',check_same_thread=False)
    db.executescript("""
    pragma journal_mode=WAL;
    pragma synchronous=FULL;
    create table if not exists analog(log text,seq integer,rtc text,received real,uptime integer,ain0_mv integer,ain1_mv integer,adc0_mv integer,adc1_mv integer,power_mv integer,rail_mv integer,level text,primary key(log,seq));
    create index if not exists analog_rtc on analog(rtc);
    create table if not exists analog_cursor(log text primary key,seq integer,pos integer);
    create table if not exists sd_log(seq integer primary key, synced real);
    create table if not exists samples(seq integer primary key,received real,node integer,uptime integer,temp_c real,rh real,rtc text);
    create index if not exists by_node on samples(node,seq);
    create table if not exists status(received real,mode text,power_mv integer,power text,ain0_mv integer,ain1_mv integer,adc0_mv integer,adc1_mv integer,seq integer,ack integer,pending integer,sd integer);
    create table if not exists events(received real,event_id text primary key,kind text,uptime integer,mv integer);
    """)
    fields={r[1] for r in db.execute('pragma table_info(status)')}
    for name,kind in [('source','text'),('radio','integer'),('wifi_ip','text')]:
        if name not in fields:db.execute(f'alter table status add column {name} {kind}')
    for name in SQL:
        db.execute(f'create index if not exists time_{name} on {name}(received)')
    db.commit()
    db.execute("create table if not exists node_panel(id integer primary key, label text)")
    db.execute("create table if not exists station_options(key text primary key, value text)")
    if not db.execute("select 1 from node_panel").fetchone():
        db.executemany("insert into node_panel values(?,?)",[(1,"Node 01"),(2,"Node 02")])
    db.commit()
    state['panels']=dict(db.execute('select id,label from node_panel order by id'))
    state['configured']=bool(db.execute("select 1 from station_options where key='custom'").fetchone())
    state.update(archive={},ota={},nodes={},last=0,status={},ai=None,command={},power={},job={},files=FILES,error='')
    seen.clear();live_history.clear()
    for items in live_rows.values():items.clear()
    # The previous power events remain available in the event log only.
    state.pop('alarm',None)

def edit_panel(node,label):
    with LOCK:
        check(1<=node<=247)
        panels=state['panels'].copy()
        if label is None:panels.pop(node,None)
        else:panels[node]=label.strip()[:26] or f'Node {node:02d}'
        if not 1<=len(panels)<=16:raise ValueError('Giữ từ 1 đến 16 node.')
        with db:
            db.execute('delete from node_panel')
            db.executemany('insert into node_panel values(?,?)',sorted(panels.items()))
            db.execute("insert or replace into station_options values('custom','1')")
        state.update(panels=dict(sorted(panels.items())),configured=True)
        state.pop('poll_fail',None)
        state['nodes'].pop(node,None)

def auto_panel(node):
    if node not in state['panels'] and not state['configured'] and len(state['panels'])<16:
        label=f'Node {node:02d}'
        with db:db.execute('insert or ignore into node_panel values(?,?)',(node,label))
        state['panels'][node]=label

def record(row,now):
    node,seq,up,t,h,stamp=row
    values=(int(node),int(up),float(t),float(h),stamp)
    old=db.execute('select node,uptime,temp_c,rh,rtc from samples where seq=?',(seq,)).fetchone()
    if old and old!=values:raise ValueError('SEQ conflict '+seq)
    if not old:db.execute('insert into samples values(?,?,?,?,?,?,?)',(int(seq),now,*values))

AI_HEADER='log_id,seq,rtc,uptime_ms,ain0_mv,ain1_mv,adc0_mv,adc1_mv,power_adc_mv,rail5_mv,state\n'

def ai_status(st):
    state['archive']={}
    action,_,suffix=st['action'].partition('~')
    if action.split('/')[-1].startswith('B16_') and suffix.startswith('X:'):
        st['burst']=True
        st['window']=action.split('/')[-1].startswith('B16_W4_')
        action=action.rsplit('B16_',1)[0]+action.rsplit('B16_',1)[1]
    if suffix.startswith('X:'):
        ids,_,suffix=suffix[2:].partition('~')
        values=list(map(int,ids.split('.')))
        check(len(set(values))==len(values)<=16 and all(1<=n<=247 for n in values))
        st.update(fast=True,poll=values)
        if not state['configured']:
            for n in values:auto_panel(n)
        if action.endswith('POLL_FAIL'):state['poll_fail']=True
    st['action']=action
    st['files'].append(-1)
    if not suffix:return
    if suffix=='AIERR':
        state['archive']={'error':'Không ghi được analog.csv. Kiểm tra thẻ và dòng cuối file.'}
        return
    match=re.fullmatch('AI:([0-9a-f]{16}):([0-9]{1,10}):([0-9]{1,10})',suffix)
    check(match)
    log,total,size=match[1],int(match[2]),int(match[3])
    check(len(AI_HEADER)<=size<=4294967295)
    st['files'][4]=size
    seq,pos=db.execute('select seq,pos from analog_cursor where log=?',(log,)).fetchone() or (0,0)
    a=state['archive']=dict(log=log,total=total,seq=seq,pos=pos,size=size)
    if seq>total or pos>size or (seq and (seq==total)!=(pos==size)):
        a['error']='File AI đã đổi kích thước. Kiểm tra bản gốc trên thẻ.'

def accept_ai(msg,now):
    a=state['archive']
    _,board,start,end,data=msg.split(',',4)
    start,end=int(start),int(end)
    check(board=='GW001' and a.get('log') and not a.get('error') and 0<=start<end<=a['size'])
    if end<=a['pos']:return outgoing()
    check(start==a['pos'])
    rows=data.split('|')
    check(1<=len(rows)<=8 and end-start==len(data)+1+(0 if start else len(AI_HEADER)))
    seq=a['seq']
    with db:
        for row in rows:
            fields=row.split(',')
            seq+=1
            check(len(fields)==11 and fields[0]==a['log'] and int(fields[1])==seq and fields[10]=='NORMAL')
            rtc=fields[2]
            if rtc!='NA':
                check(re.fullmatch(r'20\d\d-\d\d-\d\dT\d\d:\d\d:\d\d\+07:00',rtc))
                datetime.fromisoformat(rtc)
            uptime,*mv=map(int,fields[3:10])
            check(0<=uptime<=4294967295 and all(0<=v<=20000 for v in mv) and mv[5]==mv[4]*2)
            db.execute('insert into analog values(?,?,?,?,?,?,?,?,?,?,?,?)',
                       (a['log'],seq,rtc,now,uptime,*mv,fields[10]))
        check(seq<=a['total'] and (seq==a['total'])==(end==a['size']))
        db.execute('insert or replace into analog_cursor values(?,?,?)',(a['log'],seq,end))
    a.update(seq=seq,pos=end)
    return outgoing()


class Store(receiver.Store):
    """Delegate parsing and reply generation to the original protocol implementation."""
    def __init__(self):
        super().__init__(HOME)
        with db:
            for row in self.records.values():
                record(row,clock())
                db.execute('insert or ignore into sd_log values(?,NULL)',(int(row[1]),))

    def process(self,msg):
        with LOCK:
            try:return self.save(msg)
            except (ValueError,OSError,sqlite3.Error) as exc:
                state['error']=str(exc)[:100]
                raise ValueError(state['error']) from exc

    def save(self,msg):
        now=clock()
        p=msg.split(',')
        kind=p[0]
        if kind=='AILOG':
            try:return accept_ai(msg,now)
            except (ValueError,sqlite3.Error):
                state['archive']['error']='Bản ghi AI sai định dạng hoặc không ghi được SQLite.'
                return 'OK'
        if kind=='FILE':
            result=accept_chunk(p)
            state.update(last=now,error='')
            return result
        if kind=='POWER':
            check(len(p)==4 and p[1]=='GW001' and p[3] in ('NORMAL','WARNING','LEARNING'))
            mv=int(p[2]);check(0<=mv<=5000)
            with db:
                db.execute("insert into status(received,mode,power_mv,power,source) values(?,?,?,?,'POWER')",(now,state['status'].get('mode','ETH'),mv,p[3]))
            state.update(last=now,error='',ai=None,power=dict(ts=now,mv=mv,level=p[3],source='POWER'))
            return 'OK'
        extended=kind=='STATUS' and len(p)==27
        if extended:
            check(p[2] in ('ETH','WIFI') and p[4]=='1.2.0-LAN' and p[24] in ('0','1') and p[25] in ('0','1'))
            check(re.fullmatch('0|[0-9a-f]{16}',p[23]))
            ip=str(ipaddress.IPv4Address(p[26]))
            numbers=list(map(int,p[15:19]))
            check(all(x==-1 for x in numbers) or all(0<=x<=20000 for x in numbers))
            sizes=list(map(int,p[19:23]))
            check(all(-1<=x<=4294967295 for x in sizes))
        reply=super().process(','.join(p[:15]) if extended else msg)
        if msg=='PING':return reply
        with db:
            if kind in ('DATA','LIVE','BATCH'):
                rows=[receiver.parse_row(x.split(',')) for x in msg.split(',',2)[2].split('|')]
                for row in rows:
                    record(row,now)
                    if kind=='BATCH':
                        db.execute('insert or ignore into sd_log values(?,?)',(int(row[1]),now))
            elif kind=='EVENT':
                eid=p[2];event=self.events[eid]
                old=db.execute('select kind,uptime,mv from events where event_id=?',(eid,)).fetchone()
                if old and old!=event:raise ValueError('Event conflict')
                if not old:db.execute('insert into events values(?,?,?,?,?)',(now,eid,*event))
            elif kind=='STATUS':
                x=self.status
                ai=[x if x>=0 else None for x in numbers] if extended else [None]*4
                st=dict(mode=x['mode'],target=x['switching'],fw=x['version'],seq=x['last_seq'],
                    ack=x['last_ack'],pending=x['pending'],sd=x['sd'],mv=x['power_mv'],power=x['power'],
                    rtc=x['rtc'],ip=x['ip'],action=x['action'],ts=now,ai=ai)
                st.update(extended=extended,files=sizes if extended else [-1]*4,radio=int(p[24]) if extended else None,
                          wifi_ip=ip if extended else None,joined=extended and p[25]=='1')
                db.execute('insert into status(received,mode,power_mv,power,ain0_mv,ain1_mv,adc0_mv,adc1_mv,seq,ack,pending,sd,source,radio,wifi_ip) values(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)',
                    (now,st['mode'],st['mv'],st['power'],*ai,st['seq'],st['ack'],st['pending'],st['sd'],'STATUS',st['radio'],st['wifi_ip']))
        if kind=='STATUS':
            if not extended:state['archive']={}
            state.update(status=st,ai=[*ai,now] if ai[0] is not None else None,
                         power=dict(ts=now,mv=st['mv'],level=st['power'],source='STATUS'))
            if extended:
                c=state['command']
                if c and c['id']==p[23]:
                    c['phase']='done' if st['radio']==int(c['target']=='ON') else 'failed'
                ai_status(st)
                cap=re.fullmatch(r'GW001-LANOTA-v1/([0-9a-f]{1,8})/([0-9a-f]{64})/(.*)',st['action'])
                st.update(lan_ota=bool(cap),ota_ready=x['ota_ready'],boot=cap[1] if cap else '',elf=cap[2] if cap else '')
                if cap:
                    action=cap[3]
                    if action.startswith('W4_'):action=action[3:]
                    st['ota2']=action.startswith('OTA2_')
                    if st['ota2']:action=action[5:]
                    st['wifi_ota']=bool(st['ota2'] and action.startswith('WIFIOTA_'))
                    if st['wifi_ota']:action=action[8:]
                    st['action']=action
                reply=ota_status(st) or outgoing()
                if (st.get('fast') and state['configured'] and not state.get('poll_fail')
                    and st['poll']!=sorted(state['panels']) and (reply=='OK' or reply.startswith('AIREAD,'))):
                    reply='POLL,'+'.'.join(map(str,sorted(state['panels'])))
        elif kind=='EVENT' and not old:
            state['alarm']=(event[0],event[2],now)
            state['power']=dict(ts=now,mv=event[2],level='WARNING' if event[0]=='POWER_WARNING' else 'NORMAL',source='EVENT')
            state['ai']=None
        elif kind=='LIVE':
            n,q,up,t,h,stamp=rows[0]
            n,q=int(n),int(q)
            auto_panel(n)
            live_rows.setdefault(n,deque(maxlen=120))
            if q>seen.get(n,0):
                if not live_rows[n] or now-live_rows[n][-1][3]>=8:live_rows[n].clear()
                seen[n]=q
                live_history.appendleft((now,n,q,float(t),float(h),stamp))
                state['nodes'][n]=[q,now,float(t),float(h),stamp,now]
                live_rows[n].append([q,float(t),float(h),now])
        state.update(last=now,error='')
        return reply

class Handler(receiver.Handler):
    def receive_binary(self,raw):
        op,board,ident,pos,n=raw.decode('ascii').strip().split(',')
        n=int(n)
        check(board=='GW001' and 0<=n<=16384)
        data=self.rfile.read(n)
        check(len(data)==n)
        with LOCK:
            j=state['job']
            if op=='PART' and j.get('id')==ident and j.get('phase')=='reading':
                check(j.get('window') and n==16384 and int(pos)+n<j['size'])
            reply=save_chunk(ident,int(pos),data,True)
            return None if op=='PART' else reply

    def send_image(self):
        transfer_ota(self)

    def handle(self):
        self.request.setsockopt(socket.IPPROTO_TCP,socket.TCP_NODELAY,1)
        with LOCK:state.update(peer=self.client_address[0],contact=clock())
        super().handle()

class DirectTCP(receiver.TCP):
    allow_reuse_address=False
    def verify_request(self,request,client_address):
        local=request.getsockname()[0]
        peer=client_address[0]
        return (local==HOST and peer==BOARD) or (
            local==WIFI_HOST and ipaddress.IPv4Address(peer) in WIFI_NETWORK and peer!=WIFI_HOST)

# Single local job. Do not retry or change transport mid-image.
image=None
busy=('queued','requested','sending','boot')
OTA_BLOCK=4096
OTA_TOTAL=300
OTA_BOOT_WAIT=300
def wifi_ota_ready(s,listener=None):
    # STATUS may arrive via Ethernet, but the image destination is the
    # separately advertised Wi-Fi address, never the telemetry IP.
    if listener is None:listener=state.get('wifi',False)
    if not (listener and s.get('wifi_ota') and s.get('ota_ready') and s.get('sd')
            and s.get('radio')==1 and s.get('joined')
            and s.get('power')=='NORMAL' and 0<=clock()-s.get('ts',0)<5):
        return False
    try:
        addr=ipaddress.IPv4Address(s.get('wifi_ip'))
        return addr in WIFI_NETWORK and addr not in (
            WIFI_NETWORK.network_address,WIFI_NETWORK.broadcast_address,ipaddress.IPv4Address(WIFI_HOST))
    except (ValueError,TypeError):return False

def expire_ota():
    global image
    o=state['ota']
    if o.get('phase') in ('queued','requested','boot') and clock()>o['until']:
        phase=o['phase']
        o.update(phase='unknown' if phase=='boot' else 'failed',
                 message='Hết thời gian chờ OTA Wi-Fi · Kiểm tra kết nối, nguồn và firmware.')
        image=None

def queue_image(data):
    global image
    expire()
    s=state['status']
    if state['ota'].get('phase') in busy or state['job'].get('phase')=='reading' or state['command'].get('phase')=='queued':
        raise ValueError('Hãy chờ thao tác trước kết thúc.')
    if not s.get('wifi_ota'):
        raise ValueError('Cần nạp firmware Wi-Fi OTA mới qua USB trước.')
    if not wifi_ota_ready(s) or state['power'].get('level')!='NORMAL':
        raise ValueError('OTA chỉ qua Wi-Fi. Bật Wi-Fi, chờ Gateway có IP cùng mạng với laptop, kiểm tra nguồn, SD và TCP 5000.')
    from image_format import validate
    validate(data)
    if b'GW001-LANOTA-v1/' not in data or b'B16_W4_OTA2_WIFIOTA_' not in data:
        raise ValueError('Chọn firmware.bin GW001 phiên bản Wi-Fi OTA mới (không dùng bản OTA Ethernet cũ).')
    image=data
    state['ota']=dict(phase='queued',message='Chờ GW001 nhận lệnh OTA Wi-Fi',
                      pos=0,size=len(data),mode='WIFI',
                      expected=data[176:208].hex(),boot=s['boot'],until=clock()+20)

def ota_status(s):
    global image
    expire_ota()
    o=state['ota']
    phase=o.get('phase')
    if phase=='queued':
        if wifi_ota_ready(s) and s['boot']==o['boot']:
            o.update(phase='requested',mode='WIFI',peer=s['wifi_ip'],paced=True,
                     message='Đang chuẩn bị OTA qua Wi-Fi',requested_at=clock(),until=clock()+25)
            return 'OTA,WIFI'
        o.update(phase='failed',message='Điều kiện nạp đã thay đổi. Chưa gửi file.')
        image=None
    elif phase in ('requested','boot','unknown') and s.get('boot') and s['boot']!=o['boot']:
        if s['elf']==o['expected']:
            o.update(phase='done',pos=o['size'],message='Bo đã khởi động đúng firmware · '+s['elf'][:8])
        else:o.update(phase='failed',message='Bo chạy bản khác với file đã chọn.')
        image=None
    elif phase in ('requested','boot') and s.get('boot')==o.get('boot') and s.get('action')=='OTA_FAILED' and s.get('ts',0)>=o.get('requested_at',0):
        o.update(phase='failed',message='Gateway dừng OTA Wi-Fi · Xem log [OTA] trên Serial.')
        image=None

class OTARejected(Exception):
    pass

def ota_reply(handler,end):
    remaining=end-time.monotonic()
    if remaining<=0:raise TimeoutError('Quá thời gian OTA')
    handler.request.settimeout(min(30,remaining))
    raw=handler.rfile.readline(128)
    if not raw:raise ConnectionError('Gateway đóng kết nối OTA')
    if not raw.endswith(b'\n'):raise ConnectionError('ACK OTA không đầy đủ')
    line=raw.decode('ascii',errors='replace').strip()
    if line.startswith('OTA_ERROR,'):
        raise OTARejected(line)
    return line

def transfer_ota(handler):
    global image
    with LOCK:
        expire_ota()
        o=state['ota']
        if o.get('phase')!='requested' or image is None:return
        local=handler.request.getsockname()[0]
        # Fail closed: never serve firmware on the Ethernet listener.
        if o.get('mode')!='WIFI' or local!=WIFI_HOST or handler.client_address[0]!=o['peer']:return
        data=image
        image=None
        path='Wi-Fi'
        o.update(phase='sending',message='Đang nạp qua Wi-Fi · ACK từng khối')
    committed=False
    all_sent=False
    error=''
    try:
        end=time.monotonic()+OTA_TOTAL
        handler.request.settimeout(30)
        handler.wfile.write(b'GWOTA003'+len(data).to_bytes(4,'big'))
        for i in range(0,len(data),OTA_BLOCK):
            remaining=end-time.monotonic()
            if remaining<=0:raise TimeoutError('Quá thời gian OTA')
            handler.request.settimeout(min(30,remaining))
            block=data[i:i+(OTA_BLOCK)]
            handler.wfile.write(block)
            pos=i+len(block)
            if pos==len(data):all_sent=True
            ack=ota_reply(handler,end)
            if ack!=f'OTA_RX,{pos}':raise OTARejected('ACK sai: '+ack)
            with LOCK:o['pos']=pos
        all_sent=True
        committed=ota_reply(handler,end)=='OTA_ACTIVATED'
        if not committed:error='ACK kích hoạt không hợp lệ'
    except OTARejected as exc:
        error=str(exc)
        # An explicit refusal (even after the last block) is a failure.
        all_sent=False
    except OSError as exc:
        error=str(exc) or type(exc).__name__
    with LOCK:
        if state['ota'] is not o:return
        if committed or all_sent:
            o.update(phase='boot',until=clock()+OTA_BOOT_WAIT,
                     message=('Đã kích hoạt qua '+path if committed else 'Chưa có ACK kích hoạt · '+error)+' · Chờ Gateway khởi động và xác nhận firmware qua kết nối đang hoạt động')
        else:
            o.update(phase='failed',message='OTA '+path+' thất bại: '+(error or 'Mất kết nối'))
        # The device may already have reconnected before this handler finished.
        st=state['status']
        if st.get('boot') and st['boot']!=o['boot'] and o['phase']=='boot':ota_status(st)
        elif st.get('boot')==o['boot'] and st.get('action')=='OTA_FAILED' and st.get('ts',0)>=o.get('requested_at',0) and o['phase']=='boot':ota_status(st)


def expire():
    expire_ota()
    c,j=state['command'],state['job']
    if c.get('phase')=='queued' and clock()-c['ts']>15:c['phase']='expired'
    if j.get('phase')=='reading' and clock()-j['updated']>30:j['phase']='timeout';close_sink()

def outgoing():
    expire()
    c,j=state['command'],state['job']
    if c.get('phase')=='queued':return f"RADIO,{c['id']},{c['target']}"
    if j.get('phase')=='reading':return ("READW" if j.get("window") else "READB" if j.get("burst") else "READX" if j.get("fast") else "READ")+f",{j['id']},{j['idx']},{j['pos']},{j['size']}"
    a=state.get('archive',{})
    if a.get('log') and not a.get('error') and a['seq']<a['total']:
        return f"AIREAD,{a['pos']},{a['size']}"
    return 'OK'

def accept_chunk(p):
    check(len(p)==5 and p[1]=='GW001')
    return save_chunk(p[2],int(p[3]),b'' if p[4]=='ERR' else bytes.fromhex(p[4]),False)

_sink=None
def close_sink():
    global _sink
    f,_sink=_sink,None
    if f is not None:f.close()

def save_chunk(ident,pos,data,fast):
    global _sink
    j=state['job']
    if j.get('phase')=='reading' and ident==j['id'] and pos==j['pos']:
        if not data:
            j.update(phase='error');close_sink()
            return 'OK'
        check(fast==j['fast'] and len(data)==min(16384 if j.get("burst") else 4096 if fast else 768,j['size']-pos))
        try:
            if _sink is None:_sink=(HOME/'sd.part').open('r+b',buffering=0)
            if _sink.tell()!=pos:_sink.seek(pos)
            if _sink.write(data)!=len(data):raise OSError('Ghi thiếu dữ liệu')
            j.update(pos=pos+len(data),updated=clock())
            if j['pos']==j['size']:
                close_sink()
                os.replace(HOME/'sd.part',HOME/j['name'])
                j['phase']='ready'
        except OSError as e:
            state['error']=str(e)
            j.update(phase='error');close_sink()
            return 'OK'
    return outgoing()

def control(path):
    expire()
    st,j=state['status'],state['job']
    if state['ota'].get('phase') in busy:raise ValueError('Đang cập nhật firmware.')
    if path=='/cancel':
        if j.get('phase')=='reading':j['phase']='cancelled';close_sink()
        return
    if not st.get('extended') or clock()-st['ts']>=8 or state['power'].get('level')!='NORMAL':
        raise ValueError('Cần firmware 1.2.0-LAN, nguồn ổn định và STATUS mới.')
    if path in ('/radio/ON','/radio/OFF'):
        state['command']=dict(id=secrets.token_hex(8),target=path.split('/')[-1],ts=clock(),phase='queued')
        return
    if path.startswith('/read/') and path[6:] in FILES:
        i=FILES.index(path[6:]);size=st['files'][i]
        if j.get('phase')=='reading' or not st['sd'] or size<=0:raise ValueError('Tệp chưa sẵn sàng')
        if shutil.disk_usage(HOME).free<size+10485760:raise ValueError('Thiếu dung lượng ổ đĩa')
        close_sink()
        (HOME/'sd.part').write_bytes(b'')
        state['job']=dict(phase='reading',fast=bool(st.get('fast')),burst=bool(st.get('burst')),window=bool(st.get('window')),started=clock(),name=FILES[i],idx=i,id=secrets.token_hex(8),size=size,pos=0,updated=clock())
        return
    raise ValueError('Lệnh không hợp lệ')

def snapshot():
    expire()
    now=clock()
    valid={n:r for n,r in state['nodes'].items() if 0<=now-r[5]<8}
    series={n:list(live_rows[n]) if n in valid else [] for n in state['panels']}
    latest=sorted([[r[3],n,r[0],r[1],r[2]] for n in valid for r in series[n]],reverse=True)[:3]
    series['ai']=db.execute('select received,ain0_mv,ain1_mv,power_mv from status order by rowid desc limit 120').fetchall()[::-1]
    return json.dumps(dict(state,nodes=valid,now=now,series=series,latest=latest,
         events=db.execute(SQL['events']+' order by rowid desc limit 30').fetchall(),
         recent=db.execute("select datetime(d.synced,'unixepoch','localtime'),node,s.seq,uptime,temp_c,rh,rtc from sd_log d join samples s on d.seq=s.seq order by d.seq desc limit 10").fetchall()),allow_nan=False).encode()

def filters(table,url):
    params=parse_qs(urlsplit(url).query)
    tests,values=[],[]
    for field,op in [('start','>='),('end','<')]:
        if field in params:
            day=date.fromisoformat(params[field][0])+timedelta(days=int(field=='end'))
            if table=='analog':
                tests.append("rtc!='NA' and rtc "+op+" ?")
                values.append(day.isoformat())
                continue
            tests.append('received '+op+' ?')
            values.append(time.mktime(day.timetuple()))
    group=params.get('group',[''])[0]
    if group and table!='analog':
        col,allowed={'samples':('node',tuple(map(str,range(1,248)))),'status':('mode',('ETH','WIFI')),
                     'events':('kind',('POWER_WARNING','POWER_RECOVERED'))}[table]
        check(group in allowed)
        tests.append(col+'=?');values.append(group)
    return (' where '+' and '.join(tests) if tests else ' where 1=1'),values

def database_info():
    info={}
    path=HOME/'gateway.sqlite3'
    with sqlite3.connect(path) as read:
        for name in SQL:
            info[name]=read.execute(f'select count(*) from {name}').fetchone()[0]
        info['size']=sum(p.stat().st_size for p in [path,Path(str(path)+'-wal')] if p.exists())
        info['free']=shutil.disk_usage(HOME).free
    return info

class Web(BaseHTTPRequestHandler):
    def log_message(self,*args):pass
    def send(self,data,typ='application/json',code=200,name=None):
        self.send_response(code)
        self.send_header('Content-Type',typ)
        self.send_header('Cache-Control','no-store')
        self.send_header('X-Frame-Options','DENY')
        if name:self.send_header('Content-Disposition','attachment; filename="'+name+'"')
        self.end_headers()
        if isinstance(data,bytes):self.wfile.write(data)
        else:shutil.copyfileobj(data,self.wfile)
    def allowed(self):
        return self.headers.get('Host')==f'127.0.0.1:{PORT}'
    def do_POST(self):
        if not self.allowed() or self.headers.get('Origin')!=f'http://127.0.0.1:{PORT}' or self.headers.get('X-Panel')!='1':
            return self.send_error(403)
        try:
            if self.path=='/ota':
                from image_format import MAX
                n=int(self.headers.get('Content-Length','0'))
                if not 256<=n<=MAX:raise ValueError('Kích thước file không phù hợp.')
                self.connection.settimeout(10)
                content=self.rfile.read(n)
                if len(content)!=n:raise ValueError('Thiếu dữ liệu.')
                with LOCK:queue_image(content)
            else:
                with LOCK:control(self.path)
            self.send(b'{}')
        except (ValueError,OSError,ImportError) as e:
            self.send(json.dumps(str(e)).encode(),code=400)

    def do_GET(self):
        if not self.allowed():return self.send_error(403)
        path=urlsplit(self.path).path
        if path=='/':return self.send((ROOT/'monitor.html').read_bytes(),'text/html; charset=utf-8')
        if path in ('/preview','/download'):
            with LOCK:
                j=state['job']
                if not j or self.path!=path+'?id='+j['id']:return self.send_error(404)
                if path=='/preview' and j['phase']=='reading' and j['pos']:
                    with (HOME/'sd.part').open('rb') as f:chunk=f.read(16384)
                    return self.send(chunk,'text/plain; charset=utf-8')
                if j['phase']!='ready':return self.send_error(404)
                name=j['name']
                stream=(HOME/name).open('rb')
            with stream:
                if path=='/preview':return self.send(stream.read(16384),'text/plain; charset=utf-8')
                return self.send(stream,'application/octet-stream',name=name)
        if path=='/info':return self.send(json.dumps(database_info()).encode())
        match=re.fullmatch(r'/rows/(samples|status|events|analog)/([0-9]{1,18})',path)
        if match:
            table,cursor=match.groups()
            sql=SQL[table].replace('select ','select rowid,',1)
            try:where,args=filters(table,self.path)
            except (ValueError,OverflowError,OSError):return self.send_error(400)
            with sqlite3.connect(HOME/'gateway.sqlite3') as read:
                read.execute('begin')
                extra={'samples':',avg(temp_c),avg(rh)','status':',avg(ain0_mv)/1000,avg(ain1_mv)/1000','events':'','analog':',avg(ain0_mv)/1000,avg(ain1_mv)/1000'}[table]
                stats=read.execute('select count(*),min(received),max(received)'+extra+' from '+table+where,args).fetchone()
                rows=read.execute(sql+where+' and rowid < ? order by rowid desc limit 31',
                    [*args,int(cursor) or 9223372036854775807]).fetchall()
            self.send(json.dumps(dict(stats=stats,rows=[r[1:] for r in rows[:30]],
                older=rows[29][0] if len(rows)>30 else 0)).encode())
            return
        if path=='/backup':
            with tempfile.TemporaryDirectory() as tmp:
                target=Path(tmp)/'gateway.sqlite3'
                source=sqlite3.connect(HOME/'gateway.sqlite3')
                out=sqlite3.connect(target)
                try:source.backup(out,pages=256)
                finally:out.close();source.close()
                name=time.strftime('gateway_%Y%m%d_%H%M%S.sqlite3')
                with target.open('rb') as f:self.send(f,'application/octet-stream',name=name)
            return
        if path=='/state':
            with LOCK:data=snapshot()
            return self.send(data)
        table=path[1:]
        if table in SQL or table=='sd_log':
            with sqlite3.connect(HOME/'gateway.sqlite3') as conn:
                try:where,args=filters(table,self.path)
                except (ValueError,OverflowError,OSError):return self.send_error(400)
                if table=='sd_log':
                    cur=conn.execute("select datetime(d.synced,'unixepoch','localtime') as synced_local,node,s.seq,uptime,temp_c,rh,rtc from sd_log d join samples s on d.seq=s.seq order by d.seq desc")
                else:cur=conn.execute(SQL[table]+where+' order by rowid desc',args)
                self.send(b'\xef\xbb\xbf','text/csv; charset=utf-8',name=table+'.csv')
                buf=io.StringIO()
                writer=csv.writer(buf)
                writer.writerow([r[0] for r in cur.description])
                for row in cur:
                    writer.writerow(row)
                    if buf.tell()>32768:
                        self.wfile.write(buf.getvalue().encode())
                        buf.seek(0);buf.truncate()
                self.wfile.write(buf.getvalue().encode())
            return
        self.send_error(404)

if __name__=='__main__':
    setup()
    http=ThreadingHTTPServer(('127.0.0.1',PORT),Web)
    store=Store()
    servers={}
    def listeners():
        for host,flag in [(HOST,'eth'),(WIFI_HOST,'wifi')]:
            if host in servers:continue
            try:tcp=DirectTCP((host,5000),Handler)
            except OSError:continue
            tcp.store=store
            servers[host]=tcp
            state[flag]=True
            threading.Thread(target=tcp.serve_forever,daemon=True).start()
            print('Listening',host,5000,flush=True)
        state['listener']='ready' if servers else 'busy'
    listeners()
    def retry():
        while True:
            time.sleep(4)
            listeners()
    threading.Thread(target=retry,daemon=True).start()
    url=f'http://127.0.0.1:{PORT}/'
    print(url,'Ctrl+C to stop',flush=True)
    if '--no-browser' not in sys.argv:
        for base in ('ProgramFiles(x86)','ProgramFiles','LOCALAPPDATA'):
            edge=Path(os.getenv(base,'.'))/'Microsoft/Edge/Application/msedge.exe'
            if edge.is_file():
                subprocess.Popen([str(edge),'--app='+url,'--window-size=1360,900','--no-first-run',
                                  '--user-data-dir='+str(HOME/'window')])
                break
        else:webbrowser.open(url)
    try:http.serve_forever()
    except KeyboardInterrupt:pass
