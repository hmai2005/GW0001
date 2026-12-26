import sqlite3,time
from contextlib import closing

REPORTS={
'Mẫu RS485 gần nhất':"""SELECT datetime(received,'unixepoch','localtime') AS gio_nhan,
       node, seq, temp_c, rh, rtc
FROM samples ORDER BY received DESC LIMIT 100""",
'Thống kê 24 giờ theo node':"""SELECT node, COUNT(*) AS so_mau, MIN(temp_c) AS min_C,
       ROUND(AVG(temp_c),2) AS tb_C, MAX(temp_c) AS max_C, ROUND(AVG(rh),2) AS tb_RH
FROM samples WHERE received >= strftime('%s','now') - 86400 GROUP BY node""",
'Analog và RTC':"""SELECT rtc, seq, ain0_mv/1000.0 AS AIN0_V, ain1_mv/1000.0 AS AIN1_V,
       power_mv/1000.0 AS ADC_V, rail_mv/1000.0 AS nguon_V
FROM analog ORDER BY received DESC LIMIT 100""",
'Nguồn kể cả 0 V':"""SELECT datetime(received,'unixepoch','localtime') AS gio, power_mv, power, source
FROM status WHERE power_mv IS NOT NULL ORDER BY received DESC LIMIT 100""",
'Cảnh báo và phục hồi':"""SELECT datetime(received,'unixepoch','localtime') AS gio, kind, mv, uptime, event_id
FROM events ORDER BY received DESC LIMIT 100""",
'Nhật ký đồng bộ SD':"""SELECT datetime(d.synced,'unixepoch','localtime') AS dong_bo, d.seq, s.node, s.rtc
FROM sd_log d LEFT JOIN samples s ON d.seq=s.seq ORDER BY d.seq DESC LIMIT 100"""}
def run(path,text):
    def allow(op,a,b,db,src):
        if op==sqlite3.SQLITE_SELECT:return sqlite3.SQLITE_OK
        if op==sqlite3.SQLITE_READ and a in ('samples','analog','events','status','sd_log','node_panel'):return sqlite3.SQLITE_OK
        if op==sqlite3.SQLITE_FUNCTION and b in 'min max count sum avg total round abs nullif coalesce ifnull datetime strftime date time julianday unixepoch substr lower upper length like'.split():return sqlite3.SQLITE_OK
        return sqlite3.SQLITE_DENY
    with closing(sqlite3.connect(path.resolve().as_uri()+'?mode=ro',uri=True,timeout=2)) as db:
        db.execute('PRAGMA query_only=ON')
        if hasattr(db,'setlimit'):
            db.setlimit(sqlite3.SQLITE_LIMIT_LENGTH,65536)
            db.setlimit(sqlite3.SQLITE_LIMIT_COLUMN,40)
        db.set_authorizer(allow)
        end=time.monotonic()+5
        db.set_progress_handler(lambda:time.monotonic()>end,5000)
        if not text.strip().lower().startswith(('select ','select\n','select\t','with ')):raise ValueError('Chỉ dùng SELECT hoặc WITH … SELECT.')
        cur=db.execute(text)
        rows=cur.fetchmany(501)
        return [x[0] for x in cur.description],rows[:500],len(rows)>500
